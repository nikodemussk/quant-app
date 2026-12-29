package com.quantapp.warm.auth;

import com.quantapp.warm.json.Json;

import javax.crypto.SecretKeyFactory;
import javax.crypto.spec.PBEKeySpec;
import java.io.IOException;
import java.nio.charset.StandardCharsets;
import java.nio.file.*;
import java.nio.file.attribute.PosixFilePermissions;
import java.security.GeneralSecurityException;
import java.security.MessageDigest;
import java.security.SecureRandom;
import java.time.Instant;
import java.util.*;

/**
 * Local accounts in one JSON file (owner-readable only where the file system supports it). Passwords are stored as
 * PBKDF2-HMAC-SHA256 with a random salt per user. The file is re-read when it changes, so removing a user or
 * changing a password with UserAdmin takes effect in a running warm path within a second.
 */
public final class UserStore {
    public static final int ITERATIONS = 600_000;
    public static final int MIN_PASSWORD = 12, MAX_PASSWORD = 256;
    /** Names the system itself uses in the audit log, or that would be confused with it. */
    public static final Set<String> RESERVED = Set.of("risk", "events", "system", "engine", "all", "firm", "admin", "root", "anonymous");

    public record User(String name, Role role, int iterations, String salt, String hash, String created) {}

    private final Path file;
    private final int iterations;
    private Map<String, User> users = Map.of();
    private long stamp = -1, size = -1, lastCheck;
    private final User decoy;

    public UserStore(Path file) throws IOException { this(file, ITERATIONS); }

    /** Lower iteration counts are for tests only. */
    public UserStore(Path file, int iterations) throws IOException {
        this.file = file;
        this.iterations = iterations;
        this.decoy = make("decoy", Role.VIEWER, HexFormat.of().formatHex(random(16)).toCharArray());
        reload(true);
    }

    /** Lower case only, so "Alice" and "alice" can never be two people for the four-eyes rule. */
    public static String checkName(String name) {
        if (name == null || !name.matches("[a-z0-9][a-z0-9._-]{0,31}"))
            throw new IllegalArgumentException("user names are 1-32 of a-z 0-9 . _ - and start with a letter or digit");
        if (RESERVED.contains(name)) throw new IllegalArgumentException("'" + name + "' is reserved for the system");
        return name;
    }

    public static byte[] random(int n) {
        byte[] b = new byte[n];
        new SecureRandom().nextBytes(b);
        return b;
    }

    private static byte[] derive(char[] pw, byte[] salt, int iterations) {
        PBEKeySpec spec = new PBEKeySpec(pw, salt, iterations, 256);
        try {
            return SecretKeyFactory.getInstance("PBKDF2WithHmacSHA256").generateSecret(spec).getEncoded();
        } catch (GeneralSecurityException e) {
            throw new IllegalStateException(e);
        } finally {
            spec.clearPassword();
        }
    }

    private User make(String name, Role role, char[] pw) {
        byte[] salt = random(16);
        HexFormat h = HexFormat.of();
        return new User(name, role, iterations, h.formatHex(salt), h.formatHex(derive(pw, salt, iterations)), Instant.now().toString());
    }

    /** Returns the user, or null. Costs the same for an unknown name, so timing does not reveal which names exist. */
    public User verify(String name, char[] pw) {
        User u = get(name);
        User against = u == null ? decoy : u;
        byte[] got = derive(pw, HexFormat.of().parseHex(against.salt()), against.iterations());
        boolean ok = MessageDigest.isEqual(got, HexFormat.of().parseHex(against.hash()));
        return ok && u != null ? u : null;
    }

    public synchronized User get(String name) {
        reload(false);
        return name == null ? null : users.get(name);
    }

    public synchronized List<User> list() {
        reload(false);
        return new ArrayList<>(users.values());
    }

    public synchronized void put(String name, Role role, char[] pw, boolean replace) throws IOException {
        checkName(name);
        if (pw.length < MIN_PASSWORD || pw.length > MAX_PASSWORD)
            throw new IllegalArgumentException("passwords are " + MIN_PASSWORD + " to " + MAX_PASSWORD + " characters");
        if (new String(pw).toLowerCase(Locale.ROOT).contains(name) && pw.length < name.length() + MIN_PASSWORD)
            throw new IllegalArgumentException("the password is too close to the user name");
        reload(true);
        if (users.containsKey(name) != replace) throw new IllegalArgumentException(replace ? "no user " + name : name + " already exists");
        Map<String, User> m = new TreeMap<>(users);
        m.put(name, make(name, role == null ? users.get(name).role() : role, pw));
        save(m);
    }

    public synchronized void remove(String name) throws IOException {
        reload(true);
        Map<String, User> m = new TreeMap<>(users);
        if (m.remove(name) == null) throw new IllegalArgumentException("no user " + name);
        save(m);
    }

    private void save(Map<String, User> m) throws IOException {
        Path dir = file.toAbsolutePath().getParent();
        Files.createDirectories(dir);
        boolean posix = Files.getFileStore(dir).supportsFileAttributeView("posix");
        Path tmp = posix
                ? Files.createTempFile(dir, "users", ".tmp", PosixFilePermissions.asFileAttribute(PosixFilePermissions.fromString("rw-------")))
                : Files.createTempFile(dir, "users", ".tmp");
        try {
            Files.writeString(tmp, Json.object("users", m.values()) + "\n", StandardCharsets.UTF_8);
            Files.move(tmp, file, StandardCopyOption.REPLACE_EXISTING, StandardCopyOption.ATOMIC_MOVE);
        } finally {
            Files.deleteIfExists(tmp);
        }
        reload(true);
    }

    private void reload(boolean force) {
        long now = System.nanoTime();
        if (!force && now - lastCheck < 500_000_000L) return;
        lastCheck = now;
        try {
            if (!Files.exists(file)) { users = Map.of(); stamp = -1; return; }
            long st = Files.getLastModifiedTime(file).to(java.util.concurrent.TimeUnit.NANOSECONDS), sz = Files.size(file);
            if (st == stamp && sz == size) return;
            Map<String, User> m = new TreeMap<>();
            for (Object o : (List<?>) Json.parseObject(Files.readString(file, StandardCharsets.UTF_8)).get("users")) {
                Map<?, ?> u = (Map<?, ?>) o;
                String n = checkName((String) u.get("name"));
                m.put(n, new User(n, Role.parse((String) u.get("role")), ((Number) u.get("iterations")).intValue(),
                        (String) u.get("salt"), (String) u.get("hash"), (String) u.get("created")));
            }
            users = m;
            stamp = st;
            size = sz;
        } catch (IOException | RuntimeException e) {
            // Fail closed: an unreadable store grants access to nobody.
            users = Map.of();
            stamp = -1;
            System.err.println("user store " + file + " is unreadable, nobody can sign in: " + e.getMessage());
        }
    }

    public Path file() { return file; }
}
