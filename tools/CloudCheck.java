package com.pateeerq.mhfu;

import java.io.File;
import java.nio.file.Files;
import java.util.Properties;

/** The phone's cloud save on a PC, a step at a time: the same commands as tools/mhfu_cloudcheck.cpp. Run by tools/cloud_check.py. */
final class CloudCheck {
    public static void main(String[] a) throws Exception {
        File dir = new File(a[0]).getAbsoluteFile(), prefs = new File(dir, "state/prefs");
        prefs.getParentFile().mkdirs();
        new File(dir, "root").mkdirs();
        System.load(System.getProperty("keep"));
        Properties p = new Properties();
        if (prefs.isFile()) try (java.io.InputStream in = Files.newInputStream(prefs.toPath())) { p.load(in); }
        CloudSave.Store store = new CloudSave.Store() {
            @Override public String get(String k) { return p.getProperty(k); }
            @Override public void put(String k, String v) {
                p.setProperty(k, v);
                try (java.io.OutputStream o = Files.newOutputStream(prefs.toPath())) { p.store(o, null); } catch (Exception e) { throw new RuntimeException(e); }
            }
        };
        String real = System.getenv("MHFU_CLOUD_TEST") == null ? System.getProperty("google") : null;     // keys/google.txt, for the real one
        java.util.List<String> key = real == null ? java.util.Arrays.asList("test-id", "test-secret") : Files.readAllLines(new File(real).toPath());
        CloudSave c = new CloudSave(store, new CloudKeep(), key.get(0).trim(), key.get(1).trim(), "FUC", "ULUS10391", new File(dir, "root"),
                "FreedomUniteRecomp-Android", System.getenv("MHFU_CLOUD_TEST"));
        int r = 0;
        for (int i = 1; i < a.length; i++) {
            boolean ask = false;
            switch (a[i]) {
                case "signin": r = c.signIn((code, url) -> { System.out.println("code " + code + " at " + url); System.out.flush(); }); break;
                case "skip": {                  // the player does not wait, not even for one still sending: nothing may be fetched after that
                    Thread first = new Thread(() -> c.sync(false, CloudSave.NONE)), then = new Thread(() -> c.sync(true, CloudSave.NONE));
                    first.start(); Thread.sleep(200); then.start(); Thread.sleep(400);
                    r = c.cancel() ? 0 : 4;
                    first.join(); then.join();
                    if (c.fetched) r = 4;
                    break;
                }
                case "out": c.signOut(); r = 0; break;
                default:
                    r = c.sync(!a[i].equals("send"), a[i].equals("here") ? CloudSave.HERE : a[i].equals("cloud") ? CloudSave.CLOUD : CloudSave.NONE);
                    ask = r == CloudSave.ASK && c.text.contains("choose which");
            }
            System.out.println(a[i] + ": " + r + " signed_in " + (c.signedIn() ? 1 : 0) + " ask " + (ask ? 1 : 0) + " | " + c.text);
            if (ask) System.out.println("  here " + c.hereWhen + " | cloud " + c.cloudWhen + " (" + c.cloudDevice + ")");
            System.out.flush();
        }
        System.exit(r);
    }
}
