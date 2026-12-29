package com.pateeerq.mhfu;

/** host/cloud_jni.c: what the cloud save writes goes through the game's own save keeper. */
final class CloudKeep implements CloudSave.Keep {
    @Override
    public String take(String root, String save, String[] names, byte[][] data, int[] when) {
        return put(root, save, names, data, when);
    }

    static native String put(String root, String save, String[] names, byte[][] data, int[] when);
}
