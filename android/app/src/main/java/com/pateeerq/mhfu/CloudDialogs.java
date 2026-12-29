package com.pateeerq.mhfu;

import android.app.Activity;
import android.app.AlertDialog;
import android.content.ClipData;
import android.content.ClipboardManager;
import android.content.Context;
import android.content.Intent;
import android.content.SharedPreferences;
import android.net.Uri;
import android.os.Handler;
import android.os.HandlerThread;
import android.os.Looper;
import android.widget.Toast;

import java.io.File;

/**
 * The cloud save's screens (CloudSave does the work). SetupActivity checks before
 * the game starts: only then may a save be fetched. MhfuActivity has the menu's
 * "Cloud save" and sends what the game saves, on a thread of its own.
 */
final class CloudDialogs {
    /** The build has a Google client (keys/google.txt); without one nothing of this shows. */
    static final boolean ON = !BuildConfig.GOOGLE_ID.isEmpty();
    private static final int WAIT_MS = 12000, RETRY_MS = 60000;

    private static CloudSave one;
    private static String oneTag;

    private CloudDialogs() { }

    /** The one for the release in play, the same for both activities. */
    static synchronized CloudSave get(Context c) {
        final Region r = Region.get(c);
        if (one != null && r.tag.equals(oneTag)) return one;
        final SharedPreferences p = c.getApplicationContext().getSharedPreferences("cloud", Context.MODE_PRIVATE);
        // One sign-in for all releases; what was last synced is each release's own.
        CloudSave.Store store = new CloudSave.Store() {
            private String key(String k) { return k.equals("refresh") ? k : k + "." + r.tag; }
            @Override public String get(String k) { return p.getString(key(k), ""); }
            @Override public void put(String k, String v) {
                SharedPreferences.Editor e = p.edit();
                if (k.equals("base") && v.isEmpty())           // signed in or out: for every release
                    for (String old : p.getAll().keySet()) if (old.startsWith("base.")) e.remove(old);
                e.putString(key(k), v).commit();
            }
        };
        CloudSave.Keep keep = (root, save, names, data, when) -> {
            try {
                System.loadLibrary(r.library());                // before the game's screen does
            } catch (UnsatisfiedLinkError e) {
                return "The save could not be written, so nothing was changed.";
            }
            return CloudKeep.put(root, save, names, data, when);
        };
        one = new CloudSave(store, keep, BuildConfig.GOOGLE_ID, BuildConfig.GOOGLE_SECRET, r.tag,
                r.tag.equals("FUC") ? "ULUS10391" : r.gameId, new File(c.getExternalFilesDir(null), "root"),
                "FreedomUniteRecomp (Android)", null);
        oneTag = r.tag;
        return one;
    }

    private static AlertDialog.Builder dialog(Activity a) {
        return new AlertDialog.Builder(a, android.R.style.Theme_DeviceDefault_Dialog_Alert).setTitle("Cloud save");
    }
    private static boolean gone(Activity a) { return a.isFinishing() || a.isDestroyed(); }
    private static void toast(Context c, String s) { Toast.makeText(c.getApplicationContext(), s, Toast.LENGTH_LONG).show(); }

    // ---- before the game starts (SetupActivity) ----------------------------------------------

    /** The newer save, fetched or asked about; then `next`, whatever happened. */
    static void beforePlaying(Activity a, Runnable next) {
        if (!ON || MhfuActivity.alive || !get(a).signedIn()) { next.run(); return; }
        check(a, next, CloudSave.NONE);
    }

    private static void check(Activity a, Runnable next, int choice) {
        final CloudSave c = get(a);
        final Handler ui = new Handler(Looper.getMainLooper());
        final boolean[] over = new boolean[1];                  // UI thread only
        final AlertDialog wait = dialog(a).setMessage("Checking your cloud save...").setCancelable(false)
                .setPositiveButton("Play without waiting", null).show();
        final Runnable skip = () -> {
            if (over[0] || gone(a) || !c.cancel()) return;      // too late to stop: it is done in a moment
            over[0] = true;
            wait.dismiss();
            next.run();
        };
        wait.getButton(AlertDialog.BUTTON_POSITIVE).setOnClickListener(v -> skip.run());
        final Runnable[] late = new Runnable[1];
        late[0] = () -> {
            if (over[0]) return;
            if (c.fetching) ui.postDelayed(late[0], 1000);      // it is coming in: the button can still end it
            else {
                skip.run();
                if (over[0]) toast(a, "Google Drive did not answer in time. Playing with the save on this phone.");
            }
        };
        ui.postDelayed(late[0], WAIT_MS);
        new Thread(() -> {
            final int r = c.sync(true, choice);
            ui.post(() -> {
                if (over[0]) return;
                over[0] = true;
                if (gone(a)) return;
                wait.dismiss();
                if (r == CloudSave.ASK) { ask(a, next); return; }
                if (r == CloudSave.SIGNED_OUT || r == CloudSave.FAILED) {
                    dialog(a).setMessage(c.text).setCancelable(false)
                            .setPositiveButton("Play", (d, w) -> next.run()).show();
                    return;
                }
                if (r == CloudSave.OFFLINE || c.fetched) toast(a, c.text);
                next.run();
            });
        }).start();
    }

    private static void ask(Activity a, Runnable next) {
        final CloudSave c = get(a);
        if (c.hereWhen.isEmpty()) { check(a, next, CloudSave.NONE); return; }
        dialog(a).setTitle("Which save do you want to keep?")
                .setMessage("This phone and Google Drive both have new progress.\n\nThis phone: " + c.hereWhen
                        + "\nGoogle Drive: " + c.cloudWhen + (c.cloudDevice.isEmpty() ? "" : " (" + c.cloudDevice + ")")
                        + "\n\nThe other one is kept under Save backups.")
                .setCancelable(false)
                .setPositiveButton("Google Drive", (d, w) -> check(a, next, CloudSave.CLOUD))
                .setNegativeButton("This phone", (d, w) -> check(a, next, CloudSave.HERE))
                .setNeutralButton("Decide later", (d, w) -> next.run())
                .show();
    }

    // ---- while playing (MhfuActivity) ----------------------------------------------------------

    /** Sends what the game saves. Never fetches: the game has its save in memory. */
    static final class Sender {
        private final Context ctx;
        private final CloudSave c;
        private final HandlerThread thread = new HandlerThread("cloud");
        private final Handler h;
        private volatile long retryAt;
        private int told = CloudSave.OK;

        Sender(Context context) {
            ctx = context.getApplicationContext();
            c = CloudDialogs.get(context);
            thread.start();
            h = new Handler(thread.getLooper());
            h.postDelayed(this::tick, 4000);
        }
        private void tick() {
            if (c.signedIn() && c.changed() && System.currentTimeMillis() >= retryAt) send();
            h.postDelayed(this::tick, 4000);
        }
        private void send() {
            int r = c.sync(false, CloudSave.NONE);
            retryAt = r == CloudSave.OFFLINE || r == CloudSave.FAILED ? System.currentTimeMillis() + RETRY_MS : 0;
            // Each trouble is said once, not every minute; that it was sent, always.
            int now = r == CloudSave.OK && c.askNext ? CloudSave.ASK : r;
            if (c.uploaded || now != CloudSave.OK && now != told)
                say(c.text + (r == CloudSave.ASK ? " You are asked when the game starts again." : ""));
            told = now;
        }
        private void say(String s) { new Handler(Looper.getMainLooper()).post(() -> toast(ctx, s)); }

        /** Back in front: the connection may be back too. */
        void resumed() { retryAt = 0; }
        /** The game is closing: what it saved last, if Android lets the app live that long. Else at the next start. */
        void end() {
            h.removeCallbacksAndMessages(null);
            h.post(() -> { if (c.signedIn() && c.unsent()) c.sync(false, CloudSave.NONE); });
            thread.quitSafely();
        }
    }

    /** The menu's "Cloud save". restart: the game closed and started again, at SetupActivity. */
    static void open(Activity a, Runnable restart) {
        final CloudSave c = get(a);
        if (!c.signedIn()) {
            dialog(a).setMessage("Your save is kept in your own Google Drive, and your phone and your PC take turns with it: "
                            + "sign in on both with the same account.\n\nEach save you make is sent, and a newer one is fetched when "
                            + "the game starts. The game only sees the files it made there itself.")
                    .setPositiveButton("Sign in with Google", (d, w) -> signIn(a, restart))
                    .setNegativeButton("Close", null)
                    .show();
            return;
        }
        dialog(a).setMessage("Signed in to Google Drive." + (c.text.isEmpty() ? "" : "\n\n" + c.text)
                        + "\n\nBefore you go on playing on another device, wait for \"Sent to Google Drive\".")
                .setPositiveButton("Sync now", (d, w) -> syncNow(a, restart))
                .setNeutralButton("Sign out", (d, w) -> new Thread(() -> {
                    c.signOut();
                    a.runOnUiThread(() -> toast(a, c.text));
                }).start())
                .setNegativeButton("Close", null)
                .show();
    }

    private static void syncNow(Activity a, Runnable restart) {
        final CloudSave c = get(a);
        final AlertDialog wait = dialog(a).setMessage("Syncing...").setNegativeButton("Hide", null).show();
        new Thread(() -> {
            final int r = c.sync(false, CloudSave.NONE);
            a.runOnUiThread(() -> {
                if (gone(a)) return;
                wait.dismiss();
                AlertDialog.Builder b = dialog(a).setMessage(c.text + (!c.askNext ? "" : "\n\nThe game has to start again for "
                        + "that. What you have not saved is lost."));
                if (c.askNext) b.setPositiveButton("Start again", (d, w) -> restart.run()).setNegativeButton("Later", null);
                else if (r == CloudSave.SIGNED_OUT) b.setPositiveButton("Sign in", (d, w) -> signIn(a, restart)).setNegativeButton("Close", null);
                else b.setPositiveButton("OK", null);
                b.show();
            });
        }).start();
    }

    private static void signIn(Activity a, Runnable restart) {
        final CloudSave c = get(a);
        final AlertDialog[] box = { dialog(a).setMessage("Asking Google for a code...").setCancelable(false)
                .setNegativeButton("Cancel", (d, w) -> c.stopSignIn()).show() };
        new Thread(() -> {
            final int r = c.signIn((code, url) -> a.runOnUiThread(() -> {
                if (gone(a)) return;
                box[0].dismiss();
                box[0] = dialog(a).setTitle("Your code: " + code)
                        .setMessage("Google's page asks for this code. Paste it there, choose your account and allow access to "
                                + "Google Drive. Then come back here.\n\n" + url)
                        .setCancelable(false)
                        .setPositiveButton("Copy code and open page", null)
                        .setNegativeButton("Cancel", (d, w) -> c.stopSignIn())
                        .show();
                // Set here, so that a tap does not close it: the code is still needed.
                box[0].getButton(AlertDialog.BUTTON_POSITIVE).setOnClickListener(v -> {
                    ((ClipboardManager) a.getSystemService(Context.CLIPBOARD_SERVICE)).setPrimaryClip(ClipData.newPlainText("code", code));
                    try {
                        a.startActivity(new Intent(Intent.ACTION_VIEW, Uri.parse(url)));
                    } catch (Exception e) {
                        toast(a, "No browser was found. Open " + url + " on any device and type the code there.");
                    }
                });
            }));
            a.runOnUiThread(() -> {
                if (gone(a)) return;
                box[0].dismiss();
                if (r == CloudSave.OK) syncNow(a, restart);
                else if (!c.stopped()) dialog(a).setMessage(c.text).setPositiveButton("OK", null).show();
            });
        }).start();
    }
}
