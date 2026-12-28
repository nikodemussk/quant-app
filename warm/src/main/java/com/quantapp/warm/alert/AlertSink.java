package com.quantapp.warm.alert;

import java.io.IOException;

/** Port: somewhere an alert can go. Called on the alert thread only; may block up to its own timeout. */
public interface AlertSink {
    /** Shown in the console: never includes a path, query or token, which often are the secret. */
    String describe();

    void send(Alert a) throws IOException, InterruptedException;
}
