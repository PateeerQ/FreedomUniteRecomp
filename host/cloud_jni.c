/* MHFU-Android -- the phone's cloud save (CloudSave.java) writes through savekeep.c. */
#include <jni.h>
#include <stdlib.h>
#include <string.h>

#include "savekeep.h"

#define MOST 32

/* The save takes the place of the one in root (`when` null), or only becomes a backup,
 * saved at `when` (year, month, day, hour, minute, second). null when it worked, else why not. */
JNIEXPORT jstring JNICALL Java_com_pateeerq_mhfu_CloudKeep_put(JNIEnv *env, jclass cls, jstring root, jstring save, jobjectArray names,
                                                                jobjectArray data, jintArray when) {
    (void)cls;
    mhfu_save_file f[MOST];
    jstring js[MOST];
    jbyteArray jb[MOST];
    char err[300] = "The save could not be written, so nothing was changed.";
    int n = 0, r = -1;
    const int all = (*env)->GetArrayLength(env, names);
    const char *ro = (*env)->GetStringUTFChars(env, root, NULL), *sa = (*env)->GetStringUTFChars(env, save, NULL);
    if (ro && sa && all <= MOST && (*env)->GetArrayLength(env, data) == all) {
        for (; n < all; n++) {
            js[n] = (jstring)(*env)->GetObjectArrayElement(env, names, n);
            jb[n] = (jbyteArray)(*env)->GetObjectArrayElement(env, data, n);
            f[n].name = js[n] ? (*env)->GetStringUTFChars(env, js[n], NULL) : NULL;
            f[n].data = jb[n] ? (*env)->GetByteArrayElements(env, jb[n], NULL) : NULL;
            f[n].size = jb[n] ? (size_t)(*env)->GetArrayLength(env, jb[n]) : 0;
            if (!f[n].name || !f[n].data) { n++; break; }
        }
        if (n == all && (!n || (f[n - 1].name && f[n - 1].data))) {
            if (when && (*env)->GetArrayLength(env, when) == 6) {
                jint w[6];
                mhfu_save_backup b;
                memset(&b, 0, sizeof b);
                (*env)->GetIntArrayRegion(env, when, 0, 6, w);
                b.year = w[0]; b.month = w[1]; b.day = w[2]; b.hour = w[3]; b.minute = w[4]; b.second = w[5];
                r = mhfu_saves_take_aside(ro, sa, f, n, &b);
            } else if (!when) r = mhfu_saves_take(ro, sa, f, n, err, sizeof err);
        }
        for (int i = 0; i < n; i++) {
            if (f[i].name) (*env)->ReleaseStringUTFChars(env, js[i], f[i].name);
            if (f[i].data) (*env)->ReleaseByteArrayElements(env, jb[i], (jbyte *)f[i].data, JNI_ABORT);
        }
    }
    if (ro) (*env)->ReleaseStringUTFChars(env, root, ro);
    if (sa) (*env)->ReleaseStringUTFChars(env, save, sa);
    return r == 0 ? NULL : (*env)->NewStringUTF(env, err);
}
