package com.quantapp.warm.model;

/**
 * The warm path's view of the engine's messages (schemas/ipc_messages.hpp). Prices are in the engine's
 * units (USD x 10^4); conversions to dollars happen at the edges (web, tick store).
 */
public final class Model {
    private Model() {}

    public static final double PRICE_SCALE = 10_000.0;

    public enum JournalKind {
        ORDER_SENT, REPLACE_SENT, CANCEL_SENT, ACK, FILL, REPLACED, CANCELLED, REJECTED, RISK_BREACH, KILL_SWITCH,
        FEED_GAP, FEED_RECOVERED, PARAMS_CHANGED, OVERLAY;
        public static JournalKind of(int v) { return v >= 0 && v < values().length ? values()[v] : null; }
    }

    public static final String[] RISK_VERDICTS = {"ok", "kill switch", "bad tick", "bad lot", "price collar", "order size",
            "notional", "position", "throttle", "self trade"};

    /** One block of strategy and risk parameters, in the order of ipc::ParamsBlock. */
    public record Params(double gamma, double k, double tauSeconds, double minHalfSpreadTicks, double skewTicksAtMax,
                         double pullImbalance, long quoteQty, long maxPosition, long requoteTicks, long maxSpreadTicks,
                         long joinOnly, long maxOrderQty, long maxOrderNotionalUsd, long riskMaxPosition, long collarTicks,
                         long maxMsgsPerSecond) {

        public static final String[] NAMES = {"gamma", "k", "tauSeconds", "minHalfSpreadTicks", "skewTicksAtMax", "pullImbalance",
                "quoteQty", "maxPosition", "requoteTicks", "maxSpreadTicks", "joinOnly", "maxOrderQty", "maxOrderNotionalUsd",
                "riskMaxPosition", "collarTicks", "maxMsgsPerSecond"};
        /** Parameters where a larger value means more risk: raising any of them needs a second person. */
        public static final java.util.Set<String> LIMITS = java.util.Set.of("quoteQty", "maxPosition", "maxOrderQty",
                "maxOrderNotionalUsd", "riskMaxPosition", "collarTicks", "maxMsgsPerSecond");

        public double get(String name) {
            return switch (name) {
                case "gamma" -> gamma; case "k" -> k; case "tauSeconds" -> tauSeconds;
                case "minHalfSpreadTicks" -> minHalfSpreadTicks; case "skewTicksAtMax" -> skewTicksAtMax;
                case "pullImbalance" -> pullImbalance; case "quoteQty" -> quoteQty; case "maxPosition" -> maxPosition;
                case "requoteTicks" -> requoteTicks; case "maxSpreadTicks" -> maxSpreadTicks; case "joinOnly" -> joinOnly;
                case "maxOrderQty" -> maxOrderQty; case "maxOrderNotionalUsd" -> maxOrderNotionalUsd;
                case "riskMaxPosition" -> riskMaxPosition; case "collarTicks" -> collarTicks;
                case "maxMsgsPerSecond" -> maxMsgsPerSecond;
                default -> throw new IllegalArgumentException("unknown parameter " + name);
            };
        }

        public Params with(java.util.Map<String, Double> changes) {
            double[] v = new double[NAMES.length];
            for (int i = 0; i < NAMES.length; i++) v[i] = changes.getOrDefault(NAMES[i], get(NAMES[i]));
            return new Params(v[0], v[1], v[2], v[3], v[4], v[5], (long) v[6], (long) v[7], (long) v[8], (long) v[9],
                    (long) v[10], (long) v[11], (long) v[12], (long) v[13], (long) v[14], (long) v[15]);
        }

        /** Names of limits this change would raise. */
        public java.util.List<String> raisedLimits(Params next) {
            java.util.List<String> up = new java.util.ArrayList<>();
            for (String n : LIMITS) if (next.get(n) > get(n)) up.add(n);
            java.util.Collections.sort(up);
            return up;
        }
    }

    public record SymbolInfo(int symId, String symbol, long tick, long lot) {}

    public record Snapshot(long ts, long wallNs, int symId, int working, int flags, long bidPx, long bidQty, long askPx,
                           long askQty, long ourBidPx, long ourBidQty, long ourAskPx, long ourAskQty, long position,
                           double netPnlUsd, double feesUsd, double fairPx, long ordersSent, long cancelsSent,
                           long replacesSent, long riskRejects, long fills, long makerShares, long takerShares) {
        public static final int OPERATOR_ON = 1, IN_SESSION = 2, QUOTING = 4, KILLED = 8, FEED_OK = 16, SESSION_OVER = 32, CAUTION = 64, EVENT_PAUSE = 128, FLATTENING = 256;
        public boolean has(int flag) { return (flags & flag) != 0; }
    }

    public record Fill(long ts, int symId, boolean buy, boolean taker, long price, long qty, long positionAfter) {}

    public record EngineEvent(long ts, int symId, JournalKind kind, int detail, long orderId, long price, long qty) {
        public String describe() {
            if (kind == null) return "unknown event";
            return switch (kind) {
                case RISK_BREACH -> detail >= 200 ? "invariant breach (state machine), kill switch tripped"
                        : "order blocked by pre-trade risk: " + (detail < RISK_VERDICTS.length ? RISK_VERDICTS[detail] : "code " + detail);
                case KILL_SWITCH -> detail == 1 ? "kill switch re-armed" : detail == 2 ? "engine lost the warm path: quotes pulled, re-arm to resume"
                        : detail == 3 ? "engine recovered from its journal: killed until re-armed" : "kill switch tripped: quotes pulled";
                case FEED_GAP -> "feed gap: quotes pulled until the book is recovered";
                case FEED_RECOVERED -> "feed recovered";
                case PARAMS_CHANGED -> detail == 1 ? "risk limits changed" : "quote policy changed";
                case REJECTED -> "order rejected by the venue";
                case OVERLAY -> detail == 2 ? "event overlay: quoting paused" : detail == 1 ? "event overlay: caution (half size, one tick back)" : "event overlay cleared";
                default -> kind.name().toLowerCase().replace('_', ' ');
            };
        }
    }

    public record ParamsEcho(long ts, long cmdSeq, int symId, Params params) {}

    public record Heartbeat(long ts, long wallNs, double speed, double progress, long messages, boolean killed, boolean done, long killId) {}

    public record CommandAck(long cmdSeq, long ts, boolean ok, String reason) {}
}
