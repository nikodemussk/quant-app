package com.quantapp.warm.auth;

import java.io.*;
import java.nio.charset.StandardCharsets;
import java.nio.file.Path;
import java.util.*;

/**
 * Manages the accounts of the console:
 *   java -cp quant-warm.jar com.quantapp.warm.auth.UserAdmin add NAME --role viewer|trader|approver [--users FILE]
 *   ... passwd NAME | remove NAME | list
 * The password is asked for on the terminal, or read as one line from standard input with --password-stdin.
 * It is never accepted as an argument, where the process list and the shell history would show it.
 */
public final class UserAdmin {
    public static final String DEFAULT_FILE = "data/auth/users.json";

    private UserAdmin() {}

    public static void main(String[] args) {
        try {
            System.exit(run(args, System.in, System.out));
        } catch (IllegalArgumentException | IOException e) {
            System.err.println("error: " + e.getMessage());
            System.exit(1);
        }
    }

    public static int run(String[] args, InputStream in, PrintStream out) throws IOException {
        List<String> pos = new ArrayList<>();
        String file = DEFAULT_FILE, role = null;
        boolean stdin = false;
        for (int i = 0; i < args.length; i++) {
            switch (args[i]) {
                case "--users", "--role" -> {
                    if (i + 1 >= args.length) throw new IllegalArgumentException(args[i] + " needs a value");
                    if (args[i].equals("--users")) file = args[++i]; else role = args[++i];
                }
                case "--password-stdin" -> stdin = true;
                default -> {
                    if (args[i].startsWith("-")) throw new IllegalArgumentException("unknown option " + args[i].split("=", 2)[0]);
                    pos.add(args[i]);
                }
            }
        }
        String cmd = pos.isEmpty() ? "" : pos.get(0);
        if (pos.size() != (cmd.equals("list") ? 1 : 2) || !Set.of("add", "passwd", "remove", "list").contains(cmd)) {
            out.println("usage: UserAdmin add NAME --role viewer|trader|approver | passwd NAME | remove NAME | list  [--users FILE] [--password-stdin]");
            return 2;
        }
        UserStore store = new UserStore(Path.of(file));
        switch (cmd) {
            case "list" -> { for (var u : store.list()) out.printf("%-32s %-9s %s%n", u.name(), u.role().name().toLowerCase(Locale.ROOT), u.created()); }
            case "remove" -> { store.remove(pos.get(1)); out.println("removed " + pos.get(1)); }
            default -> {
                String name = UserStore.checkName(pos.get(1));
                boolean add = cmd.equals("add");
                if (add && role == null) throw new IllegalArgumentException("add needs --role viewer|trader|approver");
                Role r = role == null ? null : Role.parse(role);
                char[] pw = stdin ? line(in) : prompt(name);
                try {
                    store.put(name, r, pw, !add);
                } finally {
                    Arrays.fill(pw, '\0');
                }
                out.println((add ? "added " : "changed ") + name + " in " + file);
            }
        }
        return 0;
    }

    private static char[] line(InputStream in) throws IOException {
        String s = new BufferedReader(new InputStreamReader(in, StandardCharsets.UTF_8)).readLine();
        if (s == null) throw new IllegalArgumentException("no password on standard input");
        return s.toCharArray();
    }

    private static char[] prompt(String name) {
        Console c = System.console();
        if (c == null) throw new IllegalArgumentException("no terminal to ask on: use --password-stdin");
        char[] a = c.readPassword("password for %s (at least %d characters): ", name, UserStore.MIN_PASSWORD);
        char[] b = c.readPassword("again: ");
        if (a == null || b == null || !Arrays.equals(a, b)) throw new IllegalArgumentException("the two passwords differ");
        return a;
    }
}
