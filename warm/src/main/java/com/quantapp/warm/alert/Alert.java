package com.quantapp.warm.alert;

/** One thing a person should know about now. {@code key} identifies the condition for deduplication. */
public record Alert(long wallMs, String severity, String kind, String key, String title, String text) {
    public static final String CRITICAL = "critical", WARNING = "warning";
}
