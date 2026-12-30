package com.quantapp.warm.control;

import com.quantapp.warm.model.Model.Params;

/**
 * Port: what the control plane can ask of the trading engine. Each call returns whether the request was handed over;
 * whether it was obeyed arrives later as an acknowledgement carrying the same {@code seq}.
 */
public interface EngineCommands {
    /** Every instrument at once. */
    int ALL = 0xFFFF;

    boolean kill(long seq);
    /** {@code killId}: the last kill the person saw. The engine refuses when there was another since. */
    boolean rearm(long seq, long killId);
    boolean enable(long seq, int symId, boolean on);
    boolean flatten(long seq, int symId);
    boolean overlay(long seq, int symId, int level, double biasTicks);
    boolean speed(long seq, double speed);
    boolean params(long seq, int symId, Params p);
}
