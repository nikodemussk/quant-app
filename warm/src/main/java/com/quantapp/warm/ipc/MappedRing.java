package com.quantapp.warm.ipc;

import java.io.IOException;
import java.lang.invoke.MethodHandles;
import java.lang.invoke.VarHandle;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.nio.MappedByteBuffer;
import java.nio.channels.FileChannel;
import java.nio.file.Files;
import java.nio.file.Path;
import java.nio.file.StandardOpenOption;

/**
 * Java side of platform/shm_ring.hpp: a single-producer single-consumer byte ring in a memory-mapped file.
 * The layout is defined there; head and tail are read and written with acquire/release semantics through a
 * VarHandle, which on x86-64 compiles to the same plain loads and stores the C++ atomics use.
 */
public final class MappedRing implements AutoCloseable {
    public static final int HEADER = 512;
    public static final int RECORD_HEADER = 8;
    static final long MAGIC = 0x31304752494E4151L; // "QARING01"
    private static final VarHandle LONGS = MethodHandles.byteBufferViewVarHandle(long[].class, ByteOrder.LITTLE_ENDIAN);
    private static final int GENERATION = 64, HEAD = 128, TAIL = 256, BEAT = 384;

    /** Receives one record; the payload buffer is only valid during the call. */
    @FunctionalInterface
    public interface Handler {
        void onRecord(int type, ByteBuffer payload);
    }

    private final FileChannel channel;
    private final MappedByteBuffer buf;
    private final int capacity;
    private final int mask;
    private long dropped;

    private MappedRing(FileChannel channel, MappedByteBuffer buf, int capacity) {
        this.channel = channel;
        this.buf = buf;
        this.capacity = capacity;
        this.mask = capacity - 1;
        buf.order(ByteOrder.LITTLE_ENDIAN);
    }

    /** Opens a ring the engine created, waiting up to {@code waitMillis} for it to appear. */
    public static MappedRing open(Path path, long waitMillis) throws IOException, InterruptedException {
        final long deadline = System.currentTimeMillis() + waitMillis;
        while (true) {
            if (Files.exists(path) && Files.size(path) > HEADER) {
                FileChannel ch = FileChannel.open(path, StandardOpenOption.READ, StandardOpenOption.WRITE);
                MappedByteBuffer b = ch.map(FileChannel.MapMode.READ_WRITE, 0, ch.size());
                b.order(ByteOrder.LITTLE_ENDIAN);
                if (b.getLong(0) == MAGIC) {
                    long cap = b.getLong(8);
                    if (cap + HEADER == ch.size()) return new MappedRing(ch, b, (int) cap);
                }
                ch.close();
            }
            if (System.currentTimeMillis() > deadline) throw new IOException("no ring at " + path + " (is mm_engine running?)");
            Thread.sleep(50);
        }
    }

    /** Creates a ring (used by tests that play the engine's part). */
    public static MappedRing create(Path path, int capacity) throws IOException {
        if (Integer.bitCount(capacity) != 1) throw new IllegalArgumentException("capacity must be a power of two");
        FileChannel ch = FileChannel.open(path, StandardOpenOption.CREATE, StandardOpenOption.TRUNCATE_EXISTING,
                StandardOpenOption.READ, StandardOpenOption.WRITE);
        MappedByteBuffer b = ch.map(FileChannel.MapMode.READ_WRITE, 0, (long) HEADER + capacity);
        b.order(ByteOrder.LITTLE_ENDIAN);
        b.putLong(8, capacity);
        LONGS.setRelease(b, 0, MAGIC);
        return new MappedRing(ch, b, capacity);
    }

    /** Consumer side. Returns the number of records handed to the handler. */
    public int read(Handler h, int maxRecords) {
        long head = (long) LONGS.getOpaque(buf, HEAD);
        final long tail = (long) LONGS.getAcquire(buf, TAIL);
        int n = 0;
        while (head < tail && n < maxRecords) {
            final int off = HEADER + (int) (head & mask);
            final int len = buf.getInt(off);
            final int type = buf.getInt(off + 4);
            if (len < RECORD_HEADER) break;
            if (type != 0) {
                ByteBuffer payload = buf.slice(off + RECORD_HEADER, len - RECORD_HEADER).order(ByteOrder.LITTLE_ENDIAN);
                h.onRecord(type, payload);
                n++;
            }
            head += len;
        }
        LONGS.setRelease(buf, HEAD, head);
        return n;
    }

    /** Producer side: false when the ring is full (the record is dropped; the caller decides what that means). */
    public boolean write(int type, ByteBuffer payload) {
        final int len = payload.remaining();
        final int need = (RECORD_HEADER + len + 7) & ~7;
        long tail = (long) LONGS.getOpaque(buf, TAIL);
        final long head = (long) LONGS.getAcquire(buf, HEAD);
        int off = (int) (tail & mask);
        final int toEnd = capacity - off;
        final int total = need <= toEnd ? need : toEnd + need;
        if (tail + total - head > capacity) { dropped++; return false; }
        if (need > toEnd) {
            buf.putInt(HEADER + off, toEnd);
            buf.putInt(HEADER + off + 4, 0);
            tail += toEnd;
            off = 0;
        }
        buf.putInt(HEADER + off, need);
        buf.putInt(HEADER + off + 4, type);
        buf.put(HEADER + off + RECORD_HEADER, payload, payload.position(), len);
        LONGS.setOpaque(buf, BEAT, System.currentTimeMillis() * 1_000_000L);
        LONGS.setRelease(buf, TAIL, tail + need);
        return true;
    }

    /** Wall-clock ns of the producer's last write (0 if never). */
    public long producerHeartbeatNs() { return (long) LONGS.getOpaque(buf, BEAT); }

    /** Producer side: "my loop is running", without a record. The engine pulls its quotes when this stops moving. */
    public void beat() { LONGS.setOpaque(buf, BEAT, System.currentTimeMillis() * 1_000_000L); }

    /** Rises by one each time an engine attaches to the ring. */
    public long generation() { return (long) LONGS.getAcquire(buf, GENERATION); }

    /** Consumer side: drop everything published so far (it was meant for a previous process). */
    public void skipBacklog() { LONGS.setRelease(buf, HEAD, (long) LONGS.getAcquire(buf, TAIL)); }

    public long dropped() { return dropped; }

    @Override
    public void close() throws IOException { channel.close(); }
}
