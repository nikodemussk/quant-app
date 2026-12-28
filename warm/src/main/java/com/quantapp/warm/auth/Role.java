package com.quantapp.warm.auth;

import java.util.Locale;

/**
 * What an account may do. Every role may read and may trip the kill switch: stopping is never gated.
 * TRADER adds every command and may propose a limit increase; APPROVER adds approving someone else's proposal.
 */
public enum Role {
    VIEWER, TRADER, APPROVER;

    public boolean canTrade() { return this != VIEWER; }
    public boolean canApprove() { return this == APPROVER; }

    public static Role parse(String s) {
        try {
            return valueOf(s.toUpperCase(Locale.ROOT));
        } catch (RuntimeException e) {
            throw new IllegalArgumentException("role must be viewer, trader or approver");
        }
    }
}
