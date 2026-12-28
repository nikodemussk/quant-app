package com.quantapp.warm.ingest;

import java.util.List;

/** A pollable source of outside information (the acquisition port). Each adapter turns one feed into InfoEvents. */
public interface Source {
    String name();

    /** Seconds between polls. */
    int intervalSeconds();

    /** Fetches and parses once. May return events seen before: the service drops duplicates by id. */
    List<InfoEvent> poll(long nowMs) throws Exception;
}
