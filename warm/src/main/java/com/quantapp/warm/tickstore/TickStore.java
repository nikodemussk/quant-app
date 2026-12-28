package com.quantapp.warm.tickstore;

import java.io.*;
import java.net.InetSocketAddress;
import java.net.Socket;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.Path;
import java.time.LocalDate;
import java.time.ZoneOffset;
import java.util.Locale;

/**
 * Tick store port, with two adapters that speak the same InfluxDB line protocol (ILP):
 *   QuestDB  ILP over TCP (QuestDB's default port 9009): rows appear in tables quotes, fills and events.
 *   File     the same lines appended to data/tickstore/YYYY-MM-DD.ilp, importable into QuestDB later
 *            (or kdb+ through the same port). Used when QuestDB is not running.
 * Writes are best-effort and never block the event loop for long: a failing QuestDB connection falls back
 * to the file store and says so.
 */
public interface TickStore extends Closeable {
    void quote(String symbol, long tsNs, double bid, long bidQty, double ask, long askQty, double ourBid, double ourAsk,
               long position, double pnlUsd);

    void fill(String symbol, long tsNs, boolean buy, boolean taker, double price, long qty, long positionAfter);

    void event(String symbol, long tsNs, String kind, String text);

    String describe();

    /** ILP formatting shared by both adapters. */
    final class Ilp {
        private Ilp() {}

        static String tag(String s) { return s.replace(" ", "\\ ").replace(",", "\\,").replace("=", "\\="); }

        static String str(String s) { return "\"" + s.replace("\\", "\\\\").replace("\"", "\\\"") + "\""; }

        static String num(double v) { return String.format(Locale.ROOT, "%.6f", v); }

        public static String quote(String sym, long ts, double bid, long bq, double ask, long aq, double ob, double oa, long pos, double pnl) {
            return "quotes,symbol=" + tag(sym) + " bid=" + num(bid) + ",bid_qty=" + bq + "i,ask=" + num(ask) + ",ask_qty=" + aq
                    + "i,our_bid=" + num(ob) + ",our_ask=" + num(oa) + ",position=" + pos + "i,pnl_usd=" + num(pnl) + " " + ts + "\n";
        }

        public static String fill(String sym, long ts, boolean buy, boolean taker, double px, long qty, long pos) {
            return "fills,symbol=" + tag(sym) + ",side=" + (buy ? "buy" : "sell") + ",liquidity=" + (taker ? "take" : "make")
                    + " price=" + num(px) + ",qty=" + qty + "i,position=" + pos + "i " + ts + "\n";
        }

        public static String event(String sym, long ts, String kind, String text) {
            return "events,symbol=" + tag(sym) + ",kind=" + tag(kind) + " text=" + str(text) + " " + ts + "\n";
        }
    }

    /** Lines to a daily file. */
    final class FileStore implements TickStore {
        private final Path dir;
        private Writer out;
        private LocalDate day;

        public FileStore(Path dir) throws IOException {
            this.dir = dir;
            Files.createDirectories(dir);
        }

        private void write(String line, long tsNs) {
            try {
                LocalDate d = LocalDate.now(ZoneOffset.UTC);
                if (out == null || !d.equals(day)) {
                    if (out != null) out.close();
                    day = d;
                    out = new BufferedWriter(new OutputStreamWriter(new FileOutputStream(dir.resolve(d + ".ilp").toFile(), true), StandardCharsets.UTF_8));
                }
                out.write(line);
            } catch (IOException e) {
                throw new UncheckedIOException(e);
            }
        }

        public void flush() throws IOException { if (out != null) out.flush(); }

        @Override public void quote(String s, long ts, double b, long bq, double a, long aq, double ob, double oa, long p, double pnl) { write(Ilp.quote(s, ts, b, bq, a, aq, ob, oa, p, pnl), ts); }
        @Override public void fill(String s, long ts, boolean buy, boolean tk, double px, long q, long p) { write(Ilp.fill(s, ts, buy, tk, px, q, p), ts); }
        @Override public void event(String s, long ts, String k, String t) { write(Ilp.event(s, ts, k, t), ts); }
        @Override public String describe() { return "file store " + dir; }
        @Override public void close() throws IOException { if (out != null) out.close(); }
    }

    /** ILP over TCP to QuestDB, falling back to a file store if the connection fails. */
    final class QuestDbStore implements TickStore {
        private final String host;
        private final int port;
        private final FileStore fallback;
        private Socket socket;
        private Writer out;
        private String state;

        public QuestDbStore(String host, int port, FileStore fallback) {
            this.host = host;
            this.port = port;
            this.fallback = fallback;
            connect();
        }

        private void connect() {
            try {
                socket = new Socket();
                socket.connect(new InetSocketAddress(host, port), 500);
                socket.setTcpNoDelay(true);
                out = new BufferedWriter(new OutputStreamWriter(socket.getOutputStream(), StandardCharsets.UTF_8), 1 << 16);
                state = "QuestDB at " + host + ":" + port;
            } catch (IOException e) {
                out = null;
                state = "QuestDB not reachable at " + host + ":" + port + " -> " + fallback.describe();
            }
        }

        private void write(String line, long ts) {
            if (out != null) {
                try {
                    out.write(line);
                    return;
                } catch (IOException e) {
                    out = null;
                    state = "QuestDB connection lost -> " + fallback.describe();
                }
            }
            fallback.write(line, ts);
        }

        public void flush() {
            try {
                if (out != null) out.flush();
                fallback.flush();
            } catch (IOException e) {
                out = null;
                state = "QuestDB connection lost -> " + fallback.describe();
            }
        }

        @Override public void quote(String s, long ts, double b, long bq, double a, long aq, double ob, double oa, long p, double pnl) { write(Ilp.quote(s, ts, b, bq, a, aq, ob, oa, p, pnl), ts); }
        @Override public void fill(String s, long ts, boolean buy, boolean tk, double px, long q, long p) { write(Ilp.fill(s, ts, buy, tk, px, q, p), ts); }
        @Override public void event(String s, long ts, String k, String t) { write(Ilp.event(s, ts, k, t), ts); }
        @Override public String describe() { return state; }

        @Override
        public void close() throws IOException {
            flush();
            if (socket != null) socket.close();
            fallback.close();
        }
    }
}
