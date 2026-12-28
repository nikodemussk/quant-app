package com.quantapp.warm.session;

import java.io.IOException;
import java.nio.file.*;

/**
 * Turns a name from a request into a path below a fixed root, or refuses. Every segment must match a strict
 * pattern (so no "..", no absolute paths, no separators or drive letters), and the real path, with symbolic links
 * resolved, must still be below the real root.
 */
public final class SafePath {
    private SafePath() {}

    public static final class NotFound extends IllegalArgumentException {
        private static final long serialVersionUID = 1L;
        public NotFound(String m) { super(m); }
    }

    public static boolean segment(String s) { return s != null && s.matches("[A-Za-z0-9_][A-Za-z0-9._=+-]{0,119}"); }

    /** {@code rel} is one or more segments joined by '/'; {@code file} says whether a file or a directory is expected. */
    public static Path resolve(Path root, String rel, boolean file) throws IOException {
        if (rel == null || rel.length() > 500) throw new IllegalArgumentException("bad name");
        Path p = root;
        for (String s : rel.split("/", -1)) {
            if (!segment(s)) throw new IllegalArgumentException("bad name");
            p = p.resolve(s);
        }
        if (!(file ? Files.isRegularFile(p) : Files.isDirectory(p))) throw new NotFound("not found: " + rel);
        Path real = p.toRealPath();
        if (!real.startsWith(root.toRealPath())) throw new IllegalArgumentException("bad name");
        return real;
    }
}
