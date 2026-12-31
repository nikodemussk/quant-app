package com.quantapp.warm.ipc;

import com.quantapp.warm.control.EngineCommands;
import com.quantapp.warm.model.Model.Params;

/** Sends commands to the engine over the shared-memory control ring. False when the ring is full: the engine is not reading. */
public final class RingCommands implements EngineCommands {
    private final MappedRing ring;

    public RingCommands(MappedRing ring) { this.ring = ring; }

    @Override public boolean kill(long seq) { return ring.write(Wire.CMD_KILL, Wire.simple(seq)); }
    @Override public boolean rearm(long seq, long killId) { return ring.write(Wire.CMD_REARM, Wire.rearm(seq, killId)); }
    @Override public boolean enable(long seq, int symId, boolean on) { return ring.write(Wire.CMD_ENABLE, Wire.enable(seq, symId, on)); }
    @Override public boolean flatten(long seq, int symId) { return ring.write(Wire.CMD_FLATTEN, Wire.flatten(seq, symId)); }
    @Override public boolean overlay(long seq, int symId, int level, double biasTicks) {
        return ring.write(Wire.CMD_SET_OVERLAY, Wire.overlay(seq, symId, level, biasTicks));
    }
    @Override public boolean speed(long seq, double speed) { return ring.write(Wire.CMD_SET_SPEED, Wire.speed(seq, speed)); }
    @Override public boolean params(long seq, int symId, Params p) { return ring.write(Wire.CMD_SET_PARAMS, Wire.setParams(seq, symId, p)); }
}
