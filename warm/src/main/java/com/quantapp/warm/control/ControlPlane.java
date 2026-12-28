package com.quantapp.warm.control;

import com.quantapp.warm.ipc.MappedRing;
import com.quantapp.warm.ipc.Wire;
import com.quantapp.warm.model.Model.CommandAck;
import com.quantapp.warm.model.Model.Params;

import java.nio.ByteBuffer;
import java.util.*;

/**
 * Control plane: the only way anything reaches the engine. Every command is checked, written to the audit log
 * with who asked and why, sent on the control ring, and its acknowledgement recorded against it.
 * Rules (design doc, section 7):
 *  - anyone can trip the kill switch; re-arming needs a named operator and a reason;
 *  - a parameter change that raises a limit needs a second, different person to approve it (four eyes);
 *    changes that only lower limits or tune the strategy apply at once;
 *  - the system itself (risk aggregator) acts as operator "risk" and can only trip the kill switch.
 * Not thread-safe by design: the warm path's event loop is its only caller.
 */
public final class ControlPlane {
    public enum Status { SENT, APPLIED, REJECTED, PENDING_APPROVAL, APPROVED, DECLINED, FAILED }

    public record Command(long seq, String operator, String action, String detail, long wallMs, Status status, String result) {}

    public record Proposal(long id, int symId, String symbol, String proposer, String reason, Params before, Params after,
                           List<String> raised, long wallMs, Status status, String decidedBy) {}

    public static final String SYSTEM = "risk";
    /** The information layer: it may only set event overlays (and, like anyone, trip the kill switch). */
    public static final String EVENTS = "events";

    static boolean isSystem(String operator) { return SYSTEM.equals(operator) || EVENTS.equals(operator); }

    private final MappedRing control;
    private final AuditLog audit;
    private long nextSeq = 1;
    private long nextProposal = 1;
    private final Map<Long, Command> commands = new LinkedHashMap<>();
    private final Map<Long, Proposal> proposals = new LinkedHashMap<>();
    private final Map<Long, Long> proposalBySeq = new HashMap<>();
    private final Map<Long, Map<String, Double>> proposedChanges = new HashMap<>();

    public ControlPlane(MappedRing control, AuditLog audit) {
        this.control = control;
        this.audit = audit;
    }

    private static String need(String operator) {
        if (operator == null || operator.isBlank()) throw new IllegalArgumentException("an operator name is required");
        if (!operator.matches("[A-Za-z0-9._-]{1,32}")) throw new IllegalArgumentException("operator names are letters, digits, . _ - (max 32)");
        return operator;
    }

    private Command send(String operator, String action, String detail, int type, ByteBuffer payload, long seq) {
        boolean ok = control.write(type, payload);
        Command c = new Command(seq, operator, action, detail, System.currentTimeMillis(), ok ? Status.SENT : Status.FAILED,
                ok ? "" : "control ring full: engine not reading");
        commands.put(seq, c);
        audit.record(operator, action, detail, ok ? "sent as command " + seq : "FAILED: control ring full");
        trim();
        return c;
    }

    private void trim() {
        while (commands.size() > 500) commands.remove(commands.keySet().iterator().next());
    }

    public Command kill(String operator, String reason) {
        need(operator);
        long seq = nextSeq++;
        return send(operator, "kill", reason == null ? "" : reason, Wire.CMD_KILL, Wire.simple(seq), seq);
    }

    public Command rearm(String operator, String reason) {
        need(operator);
        if (isSystem(operator)) throw new IllegalArgumentException("only a person can re-arm the kill switch");
        if (reason == null || reason.isBlank()) throw new IllegalArgumentException("re-arming needs a reason");
        long seq = nextSeq++;
        return send(operator, "rearm", reason, Wire.CMD_REARM, Wire.simple(seq), seq);
    }

    public Command enable(String operator, int symId, String symbol, boolean on) {
        need(operator);
        if (isSystem(operator) && on) throw new IllegalArgumentException("the system cannot switch quoting on");
        long seq = nextSeq++;
        return send(operator, on ? "enable" : "disable", symbol, Wire.CMD_ENABLE, Wire.enable(seq, symId, on), seq);
    }

    public Command flatten(String operator, int symId, String symbol) {
        need(operator);
        long seq = nextSeq++;
        return send(operator, "flatten", symbol, Wire.CMD_FLATTEN, Wire.flatten(seq, symId), seq);
    }

    /** Event overlay for one symbol (or all): 0 normal, 1 caution, 2 paused; plus a fair-value bias in ticks. */
    public Command overlay(String operator, int symId, String symbol, int level, double biasTicks, String reason) {
        need(operator);
        if (SYSTEM.equals(operator)) throw new IllegalArgumentException("the risk layer does not set overlays");
        if (level < 0 || level > 2) throw new IllegalArgumentException("overlay level is 0, 1 or 2");
        if (!(Math.abs(biasTicks) <= 0.5)) throw new IllegalArgumentException("bias must be within 0.5 ticks");
        long seq = nextSeq++;
        return send(operator, "overlay", symbol + " level " + level + (biasTicks != 0 ? " bias " + biasTicks : "")
                + (reason == null || reason.isBlank() ? "" : " (" + reason + ")"), Wire.CMD_SET_OVERLAY, Wire.overlay(seq, symId, level, biasTicks), seq);
    }

    public Command speed(String operator, double speed) {
        need(operator);
        if (speed < 0 || speed > 100_000) throw new IllegalArgumentException("speed must be between 0 and 100000");
        long seq = nextSeq++;
        return send(operator, "speed", String.valueOf(speed), Wire.CMD_SET_SPEED, Wire.speed(seq, speed), seq);
    }

    /**
     * A parameter change: applied at once if it raises no limit, otherwise held as a proposal for a second person.
     * Returns the command (applied at once) or the proposal.
     */
    public Object changeParams(String operator, int symId, String symbol, Params before, Map<String, Double> changes, String reason) {
        need(operator);
        if (isSystem(operator)) throw new IllegalArgumentException("the system cannot change parameters");
        for (String k : changes.keySet()) if (!Arrays.asList(Params.NAMES).contains(k)) throw new IllegalArgumentException("unknown parameter " + k);
        Params after = before.with(changes);
        List<String> raised = before.raisedLimits(after);
        String detail = symbol + " " + diff(before, after) + (reason == null || reason.isBlank() ? "" : " (" + reason + ")");
        if (raised.isEmpty()) {
            long seq = nextSeq++;
            return send(operator, "params", detail, Wire.CMD_SET_PARAMS, Wire.setParams(seq, symId, after), seq);
        }
        Proposal p = new Proposal(nextProposal++, symId, symbol, operator, reason, before, after, raised, System.currentTimeMillis(),
                Status.PENDING_APPROVAL, null);
        proposals.put(p.id(), p);
        proposedChanges.put(p.id(), Map.copyOf(changes));
        audit.record(operator, "propose", detail + " raises " + raised, "proposal " + p.id() + " waits for a second person");
        return p;
    }

    public Command approve(long proposalId, String approver) { return approve(proposalId, approver, null); }

    /** Id of the symbol a proposal concerns, or -1. */
    public int proposalSymbol(long proposalId) {
        Proposal p = proposals.get(proposalId);
        return p == null ? -1 : p.symId();
    }

    /**
     * Approval applies the proposed changes on top of {@code current}, the parameters in force now: anything changed
     * since the proposal was made (a limit lowered, for instance) stays as it is instead of being silently undone.
     */
    public Command approve(long proposalId, String approver, Params current) {
        need(approver);
        Proposal p = proposals.get(proposalId);
        if (p == null || p.status() != Status.PENDING_APPROVAL) throw new IllegalArgumentException("no open proposal " + proposalId);
        if (p.proposer().equalsIgnoreCase(approver)) {
            audit.record(approver, "approve", "proposal " + proposalId, "REFUSED: the proposer cannot approve their own limit increase");
            throw new IllegalArgumentException("four eyes: " + approver + " proposed this, so someone else must approve it");
        }
        if (isSystem(approver)) throw new IllegalArgumentException("the system cannot approve");
        if (current != null) {
            Params after = current.with(proposedChanges.get(proposalId));
            p = new Proposal(p.id(), p.symId(), p.symbol(), p.proposer(), p.reason(), current, after, p.raised(), p.wallMs(), p.status(), null);
        }
        long seq = nextSeq++;
        proposals.put(proposalId, new Proposal(p.id(), p.symId(), p.symbol(), p.proposer(), p.reason(), p.before(), p.after(), p.raised(),
                p.wallMs(), Status.APPROVED, approver));
        proposalBySeq.put(seq, proposalId);
        return send(approver, "approve", "proposal " + proposalId + " by " + p.proposer() + ": " + p.symbol() + " " + diff(p.before(), p.after()),
                Wire.CMD_SET_PARAMS, Wire.setParams(seq, p.symId(), p.after()), seq);
    }

    public Proposal decline(long proposalId, String operator, String reason) {
        need(operator);
        Proposal p = proposals.get(proposalId);
        if (p == null || p.status() != Status.PENDING_APPROVAL) throw new IllegalArgumentException("no open proposal " + proposalId);
        Proposal d = new Proposal(p.id(), p.symId(), p.symbol(), p.proposer(), p.reason(), p.before(), p.after(), p.raised(), p.wallMs(),
                Status.DECLINED, operator);
        proposals.put(proposalId, d);
        audit.record(operator, "decline", "proposal " + proposalId + (reason == null ? "" : " (" + reason + ")"), "declined");
        return d;
    }

    /** The engine's answer to a command. */
    public void onAck(CommandAck a) {
        Command c = commands.get(a.cmdSeq());
        if (c == null) return;
        Command done = new Command(c.seq(), c.operator(), c.action(), c.detail(), c.wallMs(), a.ok() ? Status.APPLIED : Status.REJECTED,
                a.ok() ? "applied by the engine" : a.reason());
        commands.put(c.seq(), done);
        audit.record(c.operator(), "ack", c.action() + " (command " + c.seq() + ")", a.ok() ? "applied" : "REJECTED by engine: " + a.reason());
    }

    static String diff(Params a, Params b) {
        StringBuilder s = new StringBuilder();
        for (String n : Params.NAMES) {
            double x = a.get(n), y = b.get(n);
            if (x != y) s.append(s.length() == 0 ? "" : ", ").append(n).append(' ').append(fmt(x)).append(" -> ").append(fmt(y));
        }
        return s.length() == 0 ? "no change" : s.toString();
    }

    private static String fmt(double v) { return v == Math.rint(v) ? String.valueOf((long) v) : String.valueOf(v); }

    public Collection<Command> commands() { return commands.values(); }
    public Collection<Proposal> proposals() { return proposals.values(); }
    public Command command(long seq) { return commands.get(seq); }
}
