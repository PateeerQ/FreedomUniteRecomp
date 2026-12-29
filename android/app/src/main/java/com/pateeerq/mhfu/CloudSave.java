package com.pateeerq.mhfu;

import org.json.JSONArray;
import org.json.JSONObject;

import java.io.ByteArrayOutputStream;
import java.io.File;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.net.HttpURLConnection;
import java.net.URL;
import java.net.URLEncoder;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.security.MessageDigest;
import java.text.SimpleDateFormat;
import java.util.Date;
import java.util.Locale;
import java.util.Map;
import java.util.TreeMap;
import java.util.regex.Matcher;
import java.util.regex.Pattern;
import java.util.zip.CRC32;

/**
 * The cloud save: one save, kept in the player's own Google Drive. The PC's side
 * is launcher/cloud.cpp (cloud.h says how it works): the same zip, the same
 * fingerprint, the same rules. Only one side has something new: it is sent or
 * fetched; both: the player is asked, and the other one becomes a backup.
 *
 * Nothing of Android's in here (SetupActivity and MhfuActivity have the dialogs),
 * so that tools/cloud_check.py can run it on a PC against the launcher's.
 */
final class CloudSave {
    static final int OK = 0, ASK = 1, OFFLINE = 2, SIGNED_OUT = 3, FAILED = 4;
    static final int NONE = 0, HERE = 1, CLOUD = 2;         // the player's choice

    /** Where the sign-in and the base are kept: the app's private preferences. */
    interface Store { String get(String key); void put(String key, String value); }
    /** host/savekeep.c's: a save takes the place of the one here, or (when not null) only becomes a backup. null when it worked. */
    interface Keep { String take(String root, String save, String[] names, byte[][] data, int[] when); }
    interface ShowCode { void show(String code, String url); }

    private static final String SCOPE = "https://www.googleapis.com/auth/drive.file", MAIN_FILE = "MHP2NDG.BIN";
    private static final String FOLDER = "Freedom Unite saves", FORM = "application/x-www-form-urlencoded";
    private static final int MOST = 4800000;                // Drive takes 5 MB in one piece; a save is 1.8

    private final Store store;
    private final Keep keep;
    private final String id, secret, tag, save, agent, test;
    private final File root;

    /** How the last one went, for the player. */
    volatile String text = "";
    volatile boolean fetching, askNext;                     // askNext: there is something to fetch or to ask at the next start
    String hereWhen = "", cloudWhen = "", cloudDevice = "";  // with ASK
    private String askedHere, askedThere, access;
    private long accessUntil;
    /** What the last sync did, and whether the player ended the last sign-in. */
    volatile boolean uploaded, fetched;
    private volatile String sent = "";                               // the files as they were when the last sync that worked began
    private volatile boolean stopSignIn;
    private int phase;                                      // 0 may be cancelled, 1 was, 2 is writing here

    /** test: a stand-in for Google at http://127.0.0.1:..., or null. */
    CloudSave(Store store, Keep keep, String id, String secret, String tag, String save, File root, String agent, String test) {
        this.store = store; this.keep = keep; this.id = id; this.secret = secret;
        this.tag = tag; this.save = save; this.root = root; this.agent = agent; this.test = test;
    }

    boolean signedIn() { return !get("refresh").isEmpty(); }
    private String get(String k) { String v = store.get(k); return v == null ? "" : v; }

    /** False: it is too late, a save is being written. */
    synchronized boolean cancel() { if (phase == 2) return false; phase = 1; return true; }
    private synchronized boolean commit() { if (phase != 0) return false; phase = 2; return true; }

    // ---- the save here --------------------------------------------------------------------

    private static final class Local { boolean have; String sha = "", when = ""; final TreeMap<String, byte[]> files = new TreeMap<>(); }
    private static final class Remote { boolean have; String id = "", sha = "", when = "", device = ""; }

    private File dir() { return new File(root, "ms/PSP/SAVEDATA/" + save); }

    /** Each file's size and time: it changes when the game saves. */
    private String signature() {
        TreeMap<String, String> all = new TreeMap<>();
        File[] list = dir().listFiles();
        if (list != null) for (File f : list)
            if (f.isFile() && !f.getName().endsWith(".part")) all.put(f.getName(), f.length() + ":" + f.lastModified());
        return all.toString();
    }
    /** Milliseconds since the game last wrote. */
    private long age() {
        long t = 0;
        File[] list = dir().listFiles();
        if (list != null) for (File f : list) if (f.isFile() && !f.getName().endsWith(".part")) t = Math.max(t, f.lastModified());
        return System.currentTimeMillis() - t;
    }

    /** What the game saved since the last sync that worked is there, and it is done writing. */
    boolean changed() { return unsent() && age() >= 3000; }
    boolean unsent() { return !signature().equals(sent); }

    /** Names, sizes and bytes, by name: cloud.cpp makes the same of the same files. */
    private static String fingerprint(TreeMap<String, byte[]> files) throws Exception {
        MessageDigest d = MessageDigest.getInstance("SHA-256");
        for (Map.Entry<String, byte[]> f : files.entrySet()) {
            d.update((f.getKey() + "\0" + f.getValue().length + "\0").getBytes(StandardCharsets.UTF_8));
            d.update(f.getValue());
        }
        StringBuilder o = new StringBuilder();
        for (byte b : d.digest()) o.append(String.format("%02x", b & 255));
        return o.toString();
    }

    /** The save, whole: not while the game writes it. */
    private Local read() throws Exception {
        for (int i = 0; i < 25; i++, Thread.sleep(200)) {
            Local s = new Local();
            String before = signature();
            if (before.equals("{}")) return s;
            long age = age();
            if (age >= 0 && age < 1500) continue;
            try {
                for (File f : dir().listFiles())
                    if (f.isFile() && !f.getName().endsWith(".part")) s.files.put(f.getName(), Files.readAllBytes(f.toPath()));
            } catch (IOException | NullPointerException e) { continue; }
            s.when = new SimpleDateFormat("yyyy-MM-dd HH:mm:ss", Locale.US).format(new Date(new File(dir(), MAIN_FILE).lastModified()));
            if (!signature().equals(before)) continue;
            byte[] main = s.files.get(MAIN_FILE);
            s.have = main != null && main.length > 0;
            if (s.have) s.sha = fingerprint(s.files);
            return s;
        }
        throw new Failed(FAILED, "the save on this phone could not be read");
    }

    private static final Pattern WHEN = Pattern.compile("(\\d{4})-(\\d\\d)-(\\d\\d) (\\d\\d):(\\d\\d):(\\d\\d)");
    private static int[] whenOf(String s) {
        Matcher m = WHEN.matcher(s);
        int[] o = { 2000, 1, 1, 0, 0, 0 };
        if (m.matches()) for (int i = 0; i < 6; i++) o[i] = Integer.parseInt(m.group(i + 1));
        return o;
    }
    static String show(String s) {
        if (!WHEN.matcher(s).matches()) return "an unknown time";
        int[] w = whenOf(s);
        String[] mon = { "Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec" };
        return String.format(Locale.US, "%d %s %d, %02d:%02d:%02d", w[2], mon[(w[1] + 11) % 12], w[0], w[3], w[4], w[5]);
    }

    // ---- the zip: stored, as cloud.cpp writes it --------------------------------------------

    private static void put(ByteArrayOutputStream o, long v, int bytes) { for (; bytes-- > 0; v >>= 8) o.write((int) (v & 255)); }
    private static long get(byte[] z, int at, int bytes) { long v = 0; for (int i = bytes; i-- > 0;) v = v << 8 | (z[at + i] & 255); return v; }
    private static long crc(byte[] b) { CRC32 c = new CRC32(); c.update(b, 0, b.length); return c.getValue(); }

    private byte[] zip(TreeMap<String, byte[]> files) {
        ByteArrayOutputStream o = new ByteArrayOutputStream(), dir = new ByteArrayOutputStream();
        for (Map.Entry<String, byte[]> f : files.entrySet()) {
            byte[] n = (save + "/" + f.getKey()).getBytes(StandardCharsets.UTF_8), d = f.getValue();
            int at = o.size();
            for (ByteArrayOutputStream h : new ByteArrayOutputStream[] { o, dir }) {
                put(h, h == o ? 0x04034b50L : 0x02014b50L, 4);
                if (h == dir) put(h, 20, 2);
                put(h, 20, 2); put(h, 0x0800, 2); put(h, 0, 2); put(h, 0, 2); put(h, 0x5C21, 2);
                put(h, crc(d), 4); put(h, d.length, 4); put(h, d.length, 4); put(h, n.length, 2); put(h, 0, 2);
                if (h == dir) { put(h, 0, 2); put(h, 0, 2); put(h, 0, 2); put(h, 0, 4); put(h, at, 4); }
                h.write(n, 0, n.length);
            }
            o.write(d, 0, d.length);
        }
        int at = o.size();
        o.write(dir.toByteArray(), 0, dir.size());
        put(o, 0x06054b50L, 4); put(o, 0, 4); put(o, files.size(), 2); put(o, files.size(), 2);
        put(o, dir.size(), 4); put(o, at, 4); put(o, 0, 2);
        return o.toByteArray();
    }

    /** null: not one of ours. */
    private TreeMap<String, byte[]> unzip(byte[] z) {
        TreeMap<String, byte[]> files = new TreeMap<>();
        int at = 0;
        while (at + 30 <= z.length && get(z, at, 4) == 0x04034b50L) {
            long size = get(z, at + 22, 4), n = get(z, at + 26, 2), data = at + 30 + n + get(z, at + 28, 2);
            if (get(z, at + 8, 2) != 0 || (get(z, at + 6, 2) & 9) != 0 || get(z, at + 18, 4) != size || data > z.length
                    || size > z.length - data || files.size() >= 32) return null;
            String name = new String(z, at + 30, (int) n, StandardCharsets.UTF_8);
            if (!name.startsWith(save + "/")) return null;
            name = name.substring(save.length() + 1);
            byte[] d = new byte[(int) size];
            System.arraycopy(z, (int) data, d, 0, d.length);
            if (name.isEmpty() || name.matches(".*[/\\\\:].*") || crc(d) != get(z, at + 14, 4) || files.put(name, d) != null) return null;
            at = (int) (data + size);
        }
        return files.isEmpty() || at + 4 > z.length || get(z, at, 4) != 0x02014b50L ? null : files;
    }

    // ---- Google --------------------------------------------------------------------------------

    private static final class Failed extends Exception {
        final int how;
        Failed(int how, String why) { super(why); this.how = how; }
    }
    private static final class Answer {
        int status; byte[] body;
        JSONObject json() { try { return new JSONObject(new String(body, StandardCharsets.UTF_8)); } catch (Exception e) { return new JSONObject(); } }
    }

    private static String esc(String s) throws IOException { return URLEncoder.encode(s, "UTF-8"); }
    private String auth(String path) { return (test != null ? test : "https://oauth2.googleapis.com") + path; }
    private String drive(String path) { return (test != null ? test : "https://www.googleapis.com") + path; }

    /** PATCH goes as a POST that says so: not every Java can send one, and Google takes both. */
    private Answer http(String method, String url, String token, String type, byte[] data) throws Failed {
        HttpURLConnection c = null;
        try {
            c = (HttpURLConnection) new URL(url).openConnection();
            c.setConnectTimeout(10000);
            c.setReadTimeout(30000);
            c.setRequestProperty("User-Agent", agent);
            if (token != null) c.setRequestProperty("Authorization", "Bearer " + token);
            if (method.equals("PATCH")) { c.setRequestProperty("X-HTTP-Method-Override", "PATCH"); method = "POST"; }
            c.setRequestMethod(method);
            if (data != null) {
                c.setDoOutput(true);
                c.setFixedLengthStreamingMode(data.length);
                c.setRequestProperty("Content-Type", type);
                try (OutputStream o = c.getOutputStream()) { o.write(data); }
            }
            Answer a = new Answer();
            a.status = c.getResponseCode();
            ByteArrayOutputStream b = new ByteArrayOutputStream();
            try (InputStream in = a.status >= 400 ? c.getErrorStream() : c.getInputStream()) {
                byte[] k = new byte[1 << 16];
                if (in != null) for (int n; (n = in.read(k)) > 0;) if (b.size() <= 2 * MOST) b.write(k, 0, n);
            }
            long all = c.getContentLength();
            if (all >= 0 && b.size() < all) throw new IOException("cut off");
            a.body = b.toByteArray();
            return a;
        } catch (Exception e) {
            // Never the exception's own text: it may hold the address.
            throw new Failed(OFFLINE, "no connection");
        } finally {
            if (c != null) c.disconnect();
        }
    }
    private Answer form(String path, String form) throws Failed {
        return http("POST", auth(path), null, FORM, form.getBytes(StandardCharsets.UTF_8));
    }

    private String pass(boolean fresh) throws Exception {
        String refresh = get("refresh");
        if (refresh.isEmpty()) throw new Failed(SIGNED_OUT, "");
        if (!fresh && access != null && System.currentTimeMillis() < accessUntil) return access;
        Answer a = form("/token", "client_id=" + esc(id) + "&client_secret=" + esc(secret) + "&grant_type=refresh_token&refresh_token=" + esc(refresh));
        JSONObject j = a.json();
        if (a.status == 200 && !j.optString("access_token").isEmpty()) {
            access = j.optString("access_token");
            accessUntil = System.currentTimeMillis() + Math.max(0, j.optInt("expires_in", 3600) - 60) * 1000L;
            return access;
        }
        if (j.optString("error").equals("invalid_grant")) {     // cancelled on Google's side, or too old
            if (get("refresh").equals(refresh)) store.put("refresh", "");
            access = null;
            throw new Failed(SIGNED_OUT, "");
        }
        throw new Failed(a.status >= 500 || a.status == 429 ? OFFLINE : FAILED, "Google answered " + a.status);
    }

    /** One call to Drive; a pass that ran out is renewed once. */
    private Answer call(String method, String path, String type, byte[] data) throws Exception {
        for (int i = 0;; i++) {
            Answer a = http(method, drive(path), pass(i > 0), type, data);
            if (a.status == 200) return a;
            if (a.status == 401 && i == 0) continue;
            String reason = "";
            JSONObject e = a.json().optJSONObject("error");
            JSONArray all = e == null ? null : e.optJSONArray("errors");
            if (all != null && all.optJSONObject(0) != null) reason = all.optJSONObject(0).optString("reason");
            if (reason.equals("storageQuotaExceeded")) throw new Failed(FAILED, "your Google Drive is full");
            boolean later = a.status >= 500 || a.status == 429 || reason.equals("rateLimitExceeded") || reason.equals("userRateLimitExceeded");
            throw new Failed(later ? OFFLINE : FAILED, "Google Drive answered " + a.status + (reason.isEmpty() ? "" : " (" + reason + ")"));
        }
    }

    /** The first of its kind that was made: two devices that both made one agree on it. */
    private Remote find(String kind) throws Exception {
        JSONArray l = call("GET", "/drive/v3/files?spaces=drive&pageSize=10&orderBy=createdTime&fields=" + esc("files(id,appProperties)") + "&q="
                + esc("appProperties has { key='mhfu' and value='" + kind + "' } and trashed = false"), null, null).json().optJSONArray("files");
        if (l == null) throw new Failed(OFFLINE, "Google Drive's answer made no sense");
        Remote r = new Remote();
        JSONObject f = l.optJSONObject(0);
        if (f == null) return r;
        JSONObject a = f.optJSONObject("appProperties");
        if (a == null) a = new JSONObject();
        r.have = true;
        r.id = f.optString("id"); r.sha = a.optString("sha"); r.when = a.optString("saved"); r.device = a.optString("device");
        if (r.id.isEmpty()) throw new Failed(OFFLINE, "Google Drive's answer made no sense");
        return r;
    }

    private TreeMap<String, byte[]> download(Remote r) throws Exception {
        byte[] z = call("GET", "/drive/v3/files/" + esc(r.id) + "?alt=media", null, null).body;
        TreeMap<String, byte[]> files = z.length > MOST ? null : unzip(z);
        if (files == null || !fingerprint(files).equals(r.sha))
            throw new Failed(FAILED, "the save in Google Drive arrived damaged, so nothing was changed");
        byte[] main = files.get(MAIN_FILE);
        if (main == null || main.length == 0) throw new Failed(FAILED, "the file in Google Drive is not a save, so nothing was changed");
        return files;
    }

    private void upload(Local s, Remote there) throws Exception {
        JSONObject meta = new JSONObject().put("appProperties",
                new JSONObject().put("mhfu", tag).put("sha", s.sha).put("saved", s.when).put("device", "phone"));
        if (!there.have) {
            Remote folder = find("folder");
            if (!folder.have) folder.id = call("POST", "/drive/v3/files?fields=id", "application/json; charset=UTF-8",
                    new JSONObject().put("name", FOLDER).put("mimeType", "application/vnd.google-apps.folder")
                            .put("appProperties", new JSONObject().put("mhfu", "folder")).toString().getBytes(StandardCharsets.UTF_8)).json().optString("id");
            meta.put("name", "save " + tag + ".zip").put("mimeType", "application/zip");
            if (!folder.id.isEmpty()) meta.put("parents", new JSONArray().put(folder.id));
        }
        byte[] z = zip(s.files);
        if (z.length > MOST) throw new Failed(FAILED, "the save is too big");
        String line = "mhfu-" + s.sha;
        ByteArrayOutputStream o = new ByteArrayOutputStream();
        o.write(("--" + line + "\r\nContent-Type: application/json; charset=UTF-8\r\n\r\n" + meta + "\r\n--" + line
                + "\r\nContent-Type: application/zip\r\n\r\n").getBytes(StandardCharsets.UTF_8));
        o.write(z);
        o.write(("\r\n--" + line + "--\r\n").getBytes(StandardCharsets.UTF_8));
        JSONObject j = call(there.have ? "PATCH" : "POST", "/upload/drive/v3/files" + (there.have ? "/" + esc(there.id) : "")
                + "?uploadType=multipart&fields=" + esc("id,size,appProperties"), "multipart/related; boundary=" + line, o.toByteArray()).json();
        JSONObject a = j.optJSONObject("appProperties");
        if (!j.optString("size").equals(String.valueOf(z.length)) || a == null || !a.optString("sha").equals(s.sha))
            throw new Failed(FAILED, "Google Drive did not keep the whole save");
    }

    // ---- one sync --------------------------------------------------------------------------------

    /** mayFetch: the game is not running. Blocks; never two at once. */
    int sync(boolean mayFetch, int choice) {
        // Before the wait for the other one: a cancel() during it counts.
        if (mayFetch) synchronized (this) { phase = 0; }
        synchronized (running) {
            uploaded = fetched = false;
            String before = signature();
            int r;
            try {
                r = run(mayFetch, choice);
            } catch (Failed e) {
                r = e.how;
                text = r == SIGNED_OUT ? "Google asks you to sign in again. Your saves are safe on this phone."
                        : r == OFFLINE ? "Google Drive could not be reached (" + e.getMessage() + ")." : "Cloud save: " + e.getMessage() + ".";
            } catch (Exception e) {
                r = FAILED;
                text = "Cloud save: something went wrong (" + e.getClass().getSimpleName() + ").";
            }
            fetching = false;
            if (r == OK || r == ASK) sent = fetched ? signature() : before;
            return r;
        }
    }
    private static final Object running = new Object();

    private int run(boolean mayFetch, int choice) throws Exception {
        askNext = false;
        String base = get("base");
        Local here = read();
        if (here.have && here.sha.equals(base) && !get("saved").isEmpty()) here.when = get("saved");
        Remote there = find(tag);
        int act = !there.have ? (here.have ? HERE : NONE) : !here.have ? CLOUD : here.sha.equals(there.sha) ? NONE
                : here.sha.equals(base) ? CLOUD : there.sha.equals(base) ? HERE : -1;
        if (act == -1 && choice != NONE && here.sha.equals(askedHere) && there.sha.equals(askedThere)) act = choice;
        else choice = NONE;
        if (act == -1) {
            askedHere = here.sha; askedThere = there.sha;
            hereWhen = show(here.when); cloudWhen = show(there.when); cloudDevice = there.device;
            text = "This phone and Google Drive both have new progress: choose which one to keep.";
            askNext = true;
            return ASK;
        }
        if (act == NONE) {
            if (there.have && !here.sha.equals(base)) base(here.sha, there.when);
            text = there.have ? "Your save is the same here and in Google Drive." : "No save to send yet.";
            return OK;
        }
        if (act == CLOUD) {
            if (!mayFetch) {
                text = "Google Drive has a newer save. It is fetched the next time the game starts.";
                askNext = true;
                return OK;
            }
            fetching = true;
            TreeMap<String, byte[]> files = download(there);
            if (!read().sha.equals(here.sha)) throw new Failed(FAILED, "the save on this phone changed meanwhile, so nothing was fetched");
            if (!commit()) { text = "Skipped."; return OK; }
            String err = take(files, null);
            if (err != null) { text = err; return FAILED; }
            fetched = true;
            base(there.sha, there.when);
            text = "Your save from " + show(there.when) + (there.device.isEmpty() ? "" : " (" + there.device + ")") + " was fetched from Google Drive.";
            return OK;
        }
        if (choice == HERE) {                                   // the other one is not lost either
            TreeMap<String, byte[]> files = null;
            try { files = download(there); } catch (Failed e) { if (e.how != FAILED) throw e; }
            if (files != null && take(files, whenOf(there.when)) != null)
                throw new Failed(FAILED, "the other save could not be kept as a backup, so nothing was sent. Is the storage full?");
        }
        Remote now = find(tag);
        if (now.have != there.have || !now.sha.equals(there.sha)) {
            text = "Another device sent its save just now. You will be asked which one to keep.";
            askNext = true;
            hereWhen = "";                                      // the times to show are not known yet
            return ASK;
        }
        upload(here, there);
        uploaded = true;
        base(here.sha, here.when);
        text = "Sent to Google Drive at " + new SimpleDateFormat("HH:mm", Locale.US).format(new Date()) + ".";
        return OK;
    }

    private void base(String sha, String saved) { store.put("saved", saved); store.put("base", sha); }

    private String take(TreeMap<String, byte[]> files, int[] when) {
        return keep.take(root.getAbsolutePath(), save, files.keySet().toArray(new String[0]), files.values().toArray(new byte[0][]), when);
    }

    // ---- signing in ---------------------------------------------------------------------------------

    void stopSignIn() { stopSignIn = true; }
    boolean stopped() { return stopSignIn; }

    /** Google's sign-in for devices: a code to type in the browser. Blocks until it is done. */
    int signIn(ShowCode show) {
        stopSignIn = false;
        try {
            Answer a = form("/device/code", "client_id=" + esc(id) + "&scope=" + esc(SCOPE));
            JSONObject j = a.json();
            String device = j.optString("device_code"), code = j.optString("user_code"), url = j.optString("verification_url");
            if (a.status != 200 || device.isEmpty() || code.isEmpty() || url.isEmpty()) {
                text = "Google did not give a code (answer " + a.status + "). Try again later.";
                return FAILED;
            }
            int wait = Math.max(1, j.optInt("interval", 5));
            long until = System.currentTimeMillis() + j.optInt("expires_in", 1800) * 1000L;
            show.show(code, url);
            while (System.currentTimeMillis() < until) {
                for (int i = 0; i < wait * 10; i++) {
                    if (stopSignIn) { text = "Not signed in."; return FAILED; }
                    Thread.sleep(100);
                }
                try {
                    a = form("/token", "client_id=" + esc(id) + "&client_secret=" + esc(secret) + "&device_code=" + esc(device)
                            + "&grant_type=" + esc("urn:ietf:params:oauth:grant-type:device_code"));
                } catch (Failed e) { continue; }                // no answer this time (the browser is in front)
                if (a.status >= 500) continue;
                j = a.json();
                String e = j.optString("error");
                if (e.equals("authorization_pending")) continue;
                if (e.equals("slow_down")) { wait += 5; continue; }
                if (e.equals("access_denied")) { text = "You did not allow it, so nothing was changed."; return FAILED; }
                if (e.equals("expired_token")) break;
                if (a.status != 200 || j.optString("refresh_token").isEmpty()) {
                    text = "Google did not finish the sign-in (" + (e.isEmpty() ? "answer " + a.status : e) + ").";
                    return FAILED;
                }
                if (!j.optString("scope").contains("drive.file")) {
                    text = "The box for Google Drive was not ticked. Sign in once more and tick it.";
                    return FAILED;
                }
                if (stopSignIn) return FAILED;
                access = null;
                base("", "");
                store.put("refresh", j.optString("refresh_token"));
                text = "Signed in.";
                return OK;
            }
            text = "The code ran out. Sign in once more.";
        } catch (Failed e) {
            text = "No connection to Google.";
            return OFFLINE;
        } catch (Exception e) {
            text = "The sign-in went wrong (" + e.getClass().getSimpleName() + ").";
        }
        return FAILED;
    }

    /** Off this phone, and the access cancelled at Google. The save in Drive stays. Blocks. */
    void signOut() {
        String token = get("refresh");
        store.put("refresh", "");
        base("", "");
        access = null;
        text = "Signed out, on your other devices too. The save in Google Drive stays there.";
        try { if (!token.isEmpty()) form("/revoke", "token=" + esc(token)); } catch (Exception ignored) { }
    }
}
