package com.quantapp.warm;

import com.quantapp.warm.ipc.MappedRing;

import java.io.IOException;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.nio.MappedByteBuffer;
import java.nio.channels.FileChannel;
import java.nio.file.Files;
import java.nio.file.Path;
import java.nio.file.StandardOpenOption;
import java.util.ArrayList;
import java.util.List;
import java.util.SplittableRandom;
import java.util.concurrent.TimeUnit;

/**
 * Ties MappedRing to formal/tla/ShmRing.tla, as formal/link/link.cpp does for the C++ ring. JDK alone:
 *   java -cp out/classes:out/test-classes com.quantapp.warm.RingModelTest
 *     (nothing)          every short sequence of operations, long random ones, and two threads
 *     peer RING_PEER     Java against the C++ ring, in both directions (formal/link/ring_peer.cpp)
 *     trace WORDS FILE   what the real ring did, for TLC to compare with the model (formal/eval_java.py trace)
 */
public final class RingModelTest {
    private static final int WORD = 8, HEAD = 128, TAIL = 256;

    private static void check(boolean ok, String what) {
        if (!ok) throw new AssertionError(what);
    }

    // ---- the model

    /** ShmRing.tla written out in Java. Positions count words; mem holds what the file should hold. */
    private static final class Model {
        final int cap;
        final long[] mem, care;  // care: the bits that matter; a short payload leaves the end of its last word as it was
        final List<Integer> sent = new ArrayList<>();  // payload bytes of each record; record n is sent.get(n - 1)
        long head, tail;  // published
        long h, t;        // the reader's own: where it is, and the tail it saw

        Model(int cap, long base) {
            this.cap = cap;
            mem = new long[cap];
            care = new long[cap];
            head = tail = base;
        }

        /** Begin, Check, Pad, Hdr and Body. A producer that dies has written the header but publishes nothing. */
        boolean write(int bytes, boolean dies) {
            final int n = sent.size() + 1, len = 1 + words(bytes), toEnd = cap - (int) (tail % cap);
            final int pad = len <= toEnd ? 0 : toEnd;
            if (tail + pad + len - head > cap) return false;
            if (pad > 0) put(tail, pad * WORD, -1);
            put(tail + pad, (long) n << 32 | len * WORD, -1);
            if (dies) return true;
            for (int i = 0; i < words(bytes); i++) put(tail + pad + 1 + i, word(n, i), mask(bytes - i * WORD));
            tail += pad + len;
            sent.add(bytes);
            return true;
        }

        private void put(long at, long value, long mask) {
            for (long x = head; x < tail; x++) check(x % cap != at % cap, "the model overwrites unread data");
            final int i = (int) (at % cap);
            mem[i] = value;
            care[i] = mask;
        }

        void start() { h = head; t = tail; }

        /** Take: steps over padding. False when the batch is done. */
        boolean take() {
            while (h < t && type(h) == 0) h += len(h);
            return h < t;
        }

        int len(long at) { return (int) mem[(int) (at % cap)] / WORD; }
        int type(long at) { return (int) (mem[(int) (at % cap)] >>> 32); }
    }

    private static int words(int bytes) { return (bytes + WORD - 1) / WORD; }
    private static long word(int n, int i) { return n * 1_000_003L + i + 1; }
    /** The bytes of a word that a payload with this many bytes left really writes. */
    private static long mask(int left) { return left >= WORD ? -1 : (1L << 8 * left) - 1; }

    // ---- who decides what happens next

    /** Picks one of n options. Option 0 is always the one that moves on. */
    private interface Choices { int pick(int n); }

    /** Every sequence of choices, one after the other. */
    private static final class Every implements Choices {
        private final int[] digit = new int[64], of = new int[64];
        private int at, len;

        @Override
        public int pick(int n) {
            if (at == len) { digit[len] = 0; of[len++] = n; }
            return digit[at++];
        }

        boolean next() {
            while (len > 0 && ++digit[len - 1] == of[len - 1]) len--;
            at = 0;
            return len > 0;
        }
    }

    private static Choices random(long seed) {
        final SplittableRandom g = new SplittableRandom(seed);
        return n -> g.nextInt(100) < 40 ? 0 : g.nextInt(n);
    }

    // ---- the real ring, step by step beside the model

    private static final class Death extends RuntimeException {
        private static final long serialVersionUID = 1L;
        Death() { super(null, null, false, false); }
    }

    /** One ring file with a writer and a reader on mappings of their own, and a third mapping to look at the file. */
    private static final class Rig {
        final Path path;
        final int cap;
        final int[] sizes;            // payload bytes a record may have
        final ByteBuffer broken;      // a payload that cannot be read: the producer dies while it copies
        final MappedByteBuffer file;
        MappedRing writer, reader;
        Model m;
        Choices choices;
        int budget;
        long runs, steps, delivered, deaths;
        StringBuilder log = new StringBuilder();
        List<String> lines;           // for TLC, when wanted

        Rig(Path dir, int cap, ByteBuffer broken, int... sizes) throws Exception {
            this.path = dir.resolve("ring" + cap);
            this.cap = cap;
            this.sizes = sizes;
            this.broken = broken;
            writer = MappedRing.create(path, cap * WORD);
            reader = MappedRing.open(path, 0);
            try (FileChannel ch = FileChannel.open(path, StandardOpenOption.READ, StandardOpenOption.WRITE)) {
                file = ch.map(FileChannel.MapMode.READ_WRITE, 0, ch.size());
            }
            file.order(ByteOrder.LITTLE_ENDIAN);
        }

        /** A fresh ring, `actions` choices, then the reader empties it. */
        void run(Choices c, int actions, long base) {
            choices = c;
            budget = actions;
            m = new Model(cap, base);
            log.setLength(0);
            for (int i = 0; i < cap; i++) file.putLong(MappedRing.HEADER + i * WORD, 0);
            file.putLong(HEAD, base * WORD);
            file.putLong(TAIL, base * WORD);
            try {
                while (budget > 0) act();
                if (m.head < m.tail) read(Integer.MAX_VALUE);
                check(m.head == m.tail, "the reader did not reach the end");
            } catch (AssertionError | RuntimeException e) {
                final String s = log.toString();
                throw new AssertionError(e + "\n  after:" + s.substring(Math.max(0, s.length() - 400)), e);
            }
            runs++;
        }

        private void act() {
            // Stopping after one record is not in ShmRing.tla, so it is left out of the traces.
            final int read = m.head == m.tail ? 0 : lines == null ? 2 : 1;
            final int a = pick(read + sizes.length + (broken == null ? 0 : 1));
            if (a < read) read(a == 0 ? Integer.MAX_VALUE : 1);
            else write(a - read);
        }

        int pick(int n) { budget--; steps++; return choices.pick(n); }

        /** size == sizes.length: the largest record, and the producer dies while it copies the payload. */
        void write(int size) {
            final boolean dies = size == sizes.length;
            final int bytes = sizes[dies ? size - 1 : size], n = m.sent.size() + 1;
            if (n % 50 == 0) writer = reopen(writer);  // a restart between two writes
            log.append(dies ? " writer-dies(" : " write(").append(bytes).append(')');
            final boolean fits = m.write(bytes, dies);
            if (dies && fits) {
                try {
                    writer.write(n, broken.slice(0, bytes));
                    check(false, "the write should have failed");
                } catch (InternalError expected) {
                    writer = reopen(writer);
                    deaths++;
                }
            } else {
                check(writer.write(n, payload(n, bytes)) == fits, fits ? "a record that fits was refused" : "a record that does not fit was taken");
            }
            step(fits ? dies ? 'K' : 'W' : 'F', 1 + words(bytes));
        }

        void read(int max) {
            log.append(" read[");
            m.start();
            step('S', 0);
            final int[] seen = {0};
            try {
                final int got = reader.read((type, payload) -> {
                    check(m.take(), "a record after the end of the batch");
                    final int n = m.type(m.h);
                    step('H', n);
                    check(type == n, "record " + type + " instead of " + n);
                    same(n, payload);
                    while (budget > 0) {  // the producer does not wait for us
                        final int a = pick(2 + sizes.length + (broken == null ? 0 : 1));
                        if (a == 0) break;
                        if (a == 1) throw new Death();
                        write(a - 2);
                    }
                    same(n, payload);
                    m.h += m.len(m.h);
                    seen[0]++;
                    step('D', n);
                }, max);
                check(got == seen[0], "read() returns the wrong count");
                if (got < max) check(!m.take(), "a record was left out");  // also steps over padding at the end
                m.head = m.h;
                step('E', 0);
            } catch (Death e) {  // nothing was freed: the same batch comes again
                reader = reopen(reader);
                deaths++;
                step('X', 0);
            }
            delivered += seen[0];
            log.append(" ]");
        }

        private void same(int n, ByteBuffer payload) {
            final int bytes = m.sent.get(n - 1);
            check(payload.remaining() == words(bytes) * WORD, "record " + n + " has the wrong length");
            for (int i = 0; i < words(bytes); i++)
                check(((payload.getLong(i * WORD) ^ word(n, i)) & mask(bytes - i * WORD)) == 0, "record " + n + " is torn");
        }

        /** After every step both positions and everything published and unread are what the model says. */
        private void step(char kind, int x) {
            check(file.getLong(HEAD) == m.head * WORD, "head is " + file.getLong(HEAD) + ", the model says " + m.head * WORD);
            check(file.getLong(TAIL) == m.tail * WORD, "tail is " + file.getLong(TAIL) + ", the model says " + m.tail * WORD);
            check(m.head <= m.tail && m.tail - m.head <= cap, "out of bounds");
            for (long at = m.head; at < m.tail; at++) {
                final int i = (int) (at % cap);
                check(((file.getLong(MappedRing.HEADER + i * WORD) ^ m.mem[i]) & m.care[i]) == 0, "word " + i + " of the data differs from the model");
            }
            if (lines != null) lines.add("<<\"" + kind + "\"," + x + "," + m.head + "," + m.tail + ">>");
        }

        /** What a process that starts again does. */
        MappedRing reopen(MappedRing old) {
            try { old.close(); return MappedRing.open(path, 0); } catch (IOException | InterruptedException e) { throw new IllegalStateException(e); }
        }
    }

    private static ByteBuffer payload(int n, int bytes) {
        final ByteBuffer b = ByteBuffer.allocate(words(bytes) * WORD).order(ByteOrder.LITTLE_ENDIAN);
        for (int i = 0; i < words(bytes); i++) b.putLong(i * WORD, word(n, i));
        return b.limit(bytes);
    }

    /** A mapped file cut short afterwards: reading it fails inside the copy. */
    private static ByteBuffer broken(Path dir) throws IOException {
        try (FileChannel ch = FileChannel.open(dir.resolve("broken"), StandardOpenOption.CREATE, StandardOpenOption.READ, StandardOpenOption.WRITE)) {
            final ByteBuffer b = ch.map(FileChannel.MapMode.READ_WRITE, 0, 4096);
            ch.truncate(0);
            return b;
        }
    }

    // ---- two sides at once: threads, or processes in two languages (ring_peer.cpp has the same formulas)

    private static int bytesOf(int n) { return (n * 37 + n / 7 * 11) % 201; }
    private static byte byteOf(int n, int j) { return (byte) (n * 7 + j); }
    private static final long PATIENCE_NS = 20_000_000_000L;

    private static void produce(MappedRing ring, int records) {
        final long end = System.nanoTime() + PATIENCE_NS;
        for (int n = 1; n <= records; n++) {
            final byte[] b = new byte[bytesOf(n)];
            for (int j = 0; j < b.length; j++) b[j] = byteOf(n, j);
            while (!ring.write(n, ByteBuffer.wrap(b))) {
                check(System.nanoTime() < end, "the ring stays full at record " + n);
                Thread.yield();
            }
        }
    }

    /** Reads all records. Every now and then it is slow, or dies in mid-batch and starts again. */
    private static void consume(Path path, int records) throws Exception {
        final long end = System.nanoTime() + PATIENCE_NS;
        MappedRing ring = MappedRing.open(path, 5000);  // the other side may still have to create it
        final int[] next = {1}, died = {0};
        while (next[0] <= records) {
            final int first = next[0];
            try {
                final int got = ring.read((type, p) -> {
                    check(type == next[0], "record " + type + " instead of " + next[0]);
                    final int bytes = bytesOf(type);
                    check(p.remaining() == words(bytes) * WORD, "record " + type + " has the wrong length");
                    for (int j = 0; j < bytes; j++) check(p.get(j) == byteOf(type, j), "record " + type + " is torn");
                    if (type % 5000 == 0 && died[0] != type) { died[0] = type; throw new Death(); }
                    next[0]++;
                }, 64);
                if (got == 0) Thread.yield();
            } catch (Death e) {
                next[0] = first;
                ring.close();
                ring = MappedRing.open(path, 0);
                Thread.sleep(1);
            }
            check(System.nanoTime() < end, "nothing arrives after record " + (next[0] - 1));
        }
    }

    private static void threads(Path dir) throws Exception {
        final int records = 500_000;
        final Path path = dir.resolve("threads");
        final MappedRing w = MappedRing.create(path, 1024);
        final Throwable[] wrong = {null};
        final Thread producer = new Thread(() -> { try { produce(w, records); } catch (Throwable e) { wrong[0] = e; } });
        producer.setDaemon(true);
        producer.start();
        consume(path, records);
        producer.join();
        if (wrong[0] != null) throw new AssertionError("producer: " + wrong[0], wrong[0]);
        System.out.printf("two threads: %,d records%n", records);
    }

    private static void peer(Path dir, String binary) throws Exception {
        final int records = 200_000;
        Path path = dir.resolve("cpp-to-java");
        Process p = start(binary, "write", path, records);
        try { consume(path, records); finish(p); } finally { p.destroyForcibly(); }
        path = dir.resolve("java-to-cpp");
        final MappedRing w = MappedRing.create(path, 1024);
        p = start(binary, "read", path, records);
        try { produce(w, records); finish(p); } finally { p.destroyForcibly(); }
        System.out.printf("C++ to Java and Java to C++: %,d records each way%n", records);
    }

    private static Process start(String binary, String mode, Path path, int records) throws IOException {
        return new ProcessBuilder(binary, mode, path.toString(), String.valueOf(records)).inheritIO().start();
    }

    private static void finish(Process p) throws InterruptedException {
        check(p.waitFor(20, TimeUnit.SECONDS) && p.exitValue() == 0, "the C++ side failed");
    }

    // ---- the runs

    private static final int[] FOUR = {0, 8, 16}, EIGHT = {0, 8, 16, 32};  // Lens of shm-crashes and shm-8, without the header
    private static final int[] ANY = {0, 1, 8, 13, 16, 24, 40, 55};

    private static void every(Rig rig, int actions) {
        final Every all = new Every();
        do rig.run(all, actions, 0); while (all.next());
        report(rig, "every sequence of " + actions + " actions");
    }

    /** From position 0, and across 2^32. */
    private static void random(Rig rig, int runs, int actions, long seed) {
        for (int i = 0; i < runs; i++) rig.run(random(seed + i), actions, i % 2 == 0 ? 0 : (1L << 29) - 2L * rig.cap);
        report(rig, "random");
    }

    private static void report(Rig r, String what) {
        System.out.printf("%s, %d words: %,d runs, %,d steps, %,d records read, %,d deaths%n", what, r.cap, r.runs, r.steps, r.delivered, r.deaths);
    }

    private static void trace(Path dir, int cap, Path out) throws Exception {
        final Rig rig = new Rig(dir, cap, broken(dir), cap == 4 ? FOUR : EIGHT);
        final List<String> logs = new ArrayList<>();
        final Every all = new Every();
        do logs.add(traced(rig, all, cap == 4 ? 4 : 3)); while (all.next());
        for (int i = 0; i < 200; i++) logs.add(traced(rig, random(i), 40));
        Files.writeString(out, "---- MODULE TraceData ----\nLogs == <<\n" + String.join(",\n", logs) + ">>\n====\n");
        report(rig, "traces");
    }

    private static String traced(Rig rig, Choices c, int actions) {
        rig.lines = new ArrayList<>();
        rig.run(c, actions, 0);
        return "<<" + String.join(",", rig.lines) + ">>";
    }

    public static void main(String[] args) throws Exception {
        final Path dir = Files.createTempDirectory("ring-model");
        boolean failed = false;
        try {
            if (args.length == 3 && args[0].equals("trace")) { trace(dir, Integer.parseInt(args[1]), Path.of(args[2])); return; }
            if (args.length == 2 && args[0].equals("peer")) { peer(dir, args[1]); return; }
            // Producer deaths come first and are few: once write() is compiled the JVM may report the broken payload too late.
            every(new Rig(dir, 4, broken(dir), FOUR), 4);
            random(new Rig(dir, 16, broken(dir), ANY), 20, 60, 1);
            every(new Rig(dir, 4, null, FOUR), 8);
            every(new Rig(dir, 8, null, EIGHT), 7);
            random(new Rig(dir, 8, null, ANY), 200, 2000, 1000);
            random(new Rig(dir, 16, null, ANY), 200, 2000, 2000);
            threads(dir);
            System.out.println("RingModelTest: passed");
        } catch (AssertionError e) {
            System.out.println("RingModelTest: FAILED: " + e.getMessage());
            failed = true;
        } finally {
            try (var files = Files.list(dir)) { for (Path p : files.toList()) Files.deleteIfExists(p); }
            Files.deleteIfExists(dir);
        }
        if (failed) System.exit(1);
    }
}
