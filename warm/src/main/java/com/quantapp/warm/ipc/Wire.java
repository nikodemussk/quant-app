package com.quantapp.warm.ipc;

import com.quantapp.warm.model.Model.*;

import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.nio.charset.StandardCharsets;

/** Codecs for schemas/ipc_messages.hpp. Offsets are the C++ ones; IpcSelfTest checks them against a C++ writer. */
public final class Wire {
    private Wire() {}

    public static final int SYMBOL_INFO = 1, SNAPSHOT = 2, FILL = 3, EVENT = 4, PARAMS = 5, HEARTBEAT = 6, COMMAND_ACK = 7, RESYNC = 8;
    public static final int CMD_ENABLE = 101, CMD_KILL = 102, CMD_REARM = 103, CMD_SET_PARAMS = 104, CMD_FLATTEN = 105,
            CMD_SET_SPEED = 106, CMD_SET_OVERLAY = 107, CMD_HELLO = 108;
    public static final int ALL_SYMBOLS = 0xFFFF;
    public static final int PARAMS_BLOCK_SIZE = 128;

    // ---- engine -> warm ---------------------------------------------------------------------------
    public static SymbolInfo symbolInfo(ByteBuffer b) {
        byte[] s = new byte[8];
        b.get(10, s);
        return new SymbolInfo(Short.toUnsignedInt(b.getShort(8)), new String(s, StandardCharsets.US_ASCII).trim(), b.getLong(24), b.getLong(32));
    }

    public static Snapshot snapshot(ByteBuffer b) {
        return new Snapshot(b.getLong(0), b.getLong(8), Short.toUnsignedInt(b.getShort(16)), Short.toUnsignedInt(b.getShort(18)),
                b.getInt(20), b.getLong(24), b.getLong(32), b.getLong(40), b.getLong(48), b.getLong(56), b.getLong(64),
                b.getLong(72), b.getLong(80), b.getLong(88), b.getDouble(96), b.getDouble(104), b.getDouble(112),
                b.getLong(120), b.getLong(128), b.getLong(136), b.getLong(144), b.getLong(152), b.getLong(160), b.getLong(168));
    }

    public static Fill fill(ByteBuffer b) {
        return new Fill(b.getLong(0), Short.toUnsignedInt(b.getShort(8)), b.get(10) == 0, b.get(11) != 0, b.getLong(24), b.getLong(32), b.getLong(40));
    }

    /** A fill sent again after a resync: positions are rebuilt from it, stores already have it. */
    public static boolean resent(ByteBuffer fill) { return fill.getInt(12) != 0; }

    public static EngineEvent event(ByteBuffer b) {
        return new EngineEvent(b.getLong(0), Short.toUnsignedInt(b.getShort(8)), JournalKind.of(Byte.toUnsignedInt(b.get(10))),
                Byte.toUnsignedInt(b.get(11)), b.getLong(16), b.getLong(24), b.getLong(32));
    }

    public static ParamsEcho params(ByteBuffer b) {
        return new ParamsEcho(b.getLong(0), b.getLong(8), Short.toUnsignedInt(b.getShort(16)), paramsBlock(b, 24));
    }

    public static Heartbeat heartbeat(ByteBuffer b) {
        return new Heartbeat(b.getLong(0), b.getLong(8), b.getDouble(16), b.getDouble(24), b.getLong(32), b.getInt(40) != 0, b.getInt(44) != 0, b.getLong(48));
    }

    public static CommandAck ack(ByteBuffer b) {
        byte[] r = new byte[40];
        b.get(24, r);
        int n = 0;
        while (n < r.length && r[n] != 0) n++;
        return new CommandAck(b.getLong(0), b.getLong(8), b.getInt(16) != 0, new String(r, 0, n, StandardCharsets.US_ASCII));
    }

    static Params paramsBlock(ByteBuffer b, int o) {
        return new Params(b.getDouble(o), b.getDouble(o + 8), b.getDouble(o + 16), b.getDouble(o + 24), b.getDouble(o + 32),
                b.getDouble(o + 40), b.getLong(o + 48), b.getLong(o + 56), b.getLong(o + 64), b.getLong(o + 72), b.getLong(o + 80),
                b.getLong(o + 88), b.getLong(o + 96), b.getLong(o + 104), b.getLong(o + 112), b.getLong(o + 120));
    }

    static void putParamsBlock(ByteBuffer b, int o, Params p) {
        b.putDouble(o, p.gamma()).putDouble(o + 8, p.k()).putDouble(o + 16, p.tauSeconds()).putDouble(o + 24, p.minHalfSpreadTicks())
                .putDouble(o + 32, p.skewTicksAtMax()).putDouble(o + 40, p.pullImbalance());
        b.putLong(o + 48, p.quoteQty()).putLong(o + 56, p.maxPosition()).putLong(o + 64, p.requoteTicks())
                .putLong(o + 72, p.maxSpreadTicks()).putLong(o + 80, p.joinOnly()).putLong(o + 88, p.maxOrderQty())
                .putLong(o + 96, p.maxOrderNotionalUsd()).putLong(o + 104, p.riskMaxPosition()).putLong(o + 112, p.collarTicks())
                .putLong(o + 120, p.maxMsgsPerSecond());
    }

    // ---- warm -> engine ---------------------------------------------------------------------------
    private static ByteBuffer buf(int n) { return ByteBuffer.allocate(n).order(ByteOrder.LITTLE_ENDIAN); }

    public static ByteBuffer enable(long seq, int symId, boolean on) {
        ByteBuffer b = buf(16);
        b.putLong(0, seq).putShort(8, (short) symId).put(10, (byte) (on ? 1 : 0));
        return b;
    }

    public static ByteBuffer rearm(long seq, long killId) { return buf(16).putLong(0, seq).putLong(8, killId); }
    public static ByteBuffer simple(long seq) { return buf(8).putLong(0, seq); }

    public static ByteBuffer setParams(long seq, int symId, Params p) {
        ByteBuffer b = buf(16 + PARAMS_BLOCK_SIZE);
        b.putLong(0, seq).putShort(8, (short) symId);
        putParamsBlock(b, 16, p);
        return b;
    }

    public static ByteBuffer flatten(long seq, int symId) {
        ByteBuffer b = buf(16);
        b.putLong(0, seq).putShort(8, (short) symId);
        return b;
    }

    public static ByteBuffer overlay(long seq, int symId, int caution, double biasTicks) {
        ByteBuffer b = buf(24);
        b.putLong(0, seq).putShort(8, (short) symId).put(10, (byte) caution).putDouble(16, biasTicks);
        return b;
    }

    public static ByteBuffer speed(long seq, double speed) { return buf(16).putLong(0, seq).putDouble(8, speed); }
}
