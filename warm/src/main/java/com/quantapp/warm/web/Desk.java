package com.quantapp.warm.web;

import com.quantapp.warm.control.AuditLog;
import com.quantapp.warm.control.ControlPlane;
import com.quantapp.warm.model.Model.Params;

import java.util.List;
import java.util.Map;
import java.util.function.Supplier;

/** Port: what the web edge needs from the running desk. */
public interface Desk {
    /** An instrument the engine has announced; {@code params} is null until it has reported them. */
    record Instrument(int id, String symbol, Params params) {}

    /** The console's state as JSON, and a number that grows whenever it changes. Safe from any thread. */
    String stateJson();
    long stateVersion();

    /** Runs on the desk's own thread and waits. Everything below except the audit log must be called this way. */
    <T> T onLoop(Supplier<T> f) throws Exception;

    /** The instruments called "ALL" or by one name; an unknown name is an IllegalArgumentException. */
    List<Instrument> resolve(String symbol);

    /** Null when the engine has not announced it. */
    Instrument instrument(int id);

    Map<String, Object> report(boolean isFinal);
    ControlPlane control();
    AuditLog audit();
}
