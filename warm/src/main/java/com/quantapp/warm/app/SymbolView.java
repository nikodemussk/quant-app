package com.quantapp.warm.app;

import com.quantapp.warm.model.Model.Params;
import com.quantapp.warm.model.Model.Snapshot;
import com.quantapp.warm.model.Model.SymbolInfo;
import com.quantapp.warm.refdata.ReferenceData;

/** The latest the engine said about one instrument. Owned by the event loop. */
final class SymbolView {
    SymbolInfo info;  // null until the engine announces the instrument
    ReferenceData.Instrument instrument;
    Snapshot snap;
    Params params;
    long lastStoredSecond = -1;

    boolean announced() { return info != null; }
}
