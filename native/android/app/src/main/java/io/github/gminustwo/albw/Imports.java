package io.github.gminustwo.albw;

import android.content.ContentResolver;
import android.database.Cursor;
import android.net.Uri;
import android.provider.DocumentsContract;
import android.provider.OpenableColumns;

import java.io.File;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;

/**
 * Files the player chooses with the system's file picker, copied into the app's user folder (#27): the game file
 * (Browse...) and the native code a PC built for the app (its recomp-android folder: libalbw_aot.so and module.json).
 * Android gives the app no path to a file chosen there, only its contents, and the game reads its file by path in a
 * process of its own, so the file is copied. Each returns {the path copied to, ""} or {"", why not}.
 */
final class Imports {
    static final String LIBRARY = "libalbw_aot.so";
    static final String MODULE = "module.json";

    interface Progress {
        void at(long done, long total);
    }

    private Imports() {}

    /** The game file: copied into `folder` under its own name ({path, ""}), or {"", why not} */
    static String[] game(ContentResolver resolver, Uri uri, File folder, Progress progress) {
        String name = null;
        long size = -1;
        try (Cursor c = resolver.query(uri, new String[] {OpenableColumns.DISPLAY_NAME, OpenableColumns.SIZE}, null, null, null)) {
            if (c != null && c.moveToFirst()) {
                if (!c.isNull(0)) name = c.getString(0);
                if (!c.isNull(1)) size = c.getLong(1);
            }
        } catch (RuntimeException e) {
            System.err.println("albw: the chosen file's name: " + e);
        }
        if (name == null || name.isEmpty()) name = "game.3ds";
        name = name.replace('/', '_').replace('\\', '_');
        final String lower = name.toLowerCase(java.util.Locale.ROOT);
        if (!lower.endsWith(".3ds") && !lower.endsWith(".cci") && !lower.endsWith(".cxi") && !lower.endsWith(".zcci")
            && !lower.endsWith(".zcxi")) {
            return new String[] {"", "That isn't a 3DS game file: choose a decrypted .3ds, .cci, .cxi or .zcci."};
        }
        if (!folder.isDirectory() && !folder.mkdirs()) return new String[] {"", "Could not make the folder " + folder + "."};
        if (size > 0 && folder.getUsableSpace() < size + (64L << 20)) {
            return new String[] {"", "Not enough free space for the game file: it needs " + (size >> 20) + " MB, and "
                                     + (folder.getUsableSpace() >> 20) + " MB are free."};
        }
        final File to = new File(folder, name);
        final String why = copy(resolver, uri, to, size, progress);
        return why.isEmpty() ? new String[] {to.getPath(), ""} : new String[] {"", why};
    }

    /**
     * The native code: the folder chosen (a tree), its libalbw_aot.so and module.json (or those of a recomp-android
     * folder inside it) copied into `folder`
     */
    static String[] nativeCode(ContentResolver resolver, Uri tree, File folder, Progress progress) {
        try {
            String parent = DocumentsContract.getTreeDocumentId(tree);
            String[] lib = child(resolver, tree, parent, LIBRARY), module = child(resolver, tree, parent, MODULE);
            if (lib == null) {   // (the folder above it chosen)
                final String[] inner = child(resolver, tree, parent, "recomp-android");
                if (inner != null) {
                    lib = child(resolver, tree, inner[0], LIBRARY);
                    module = child(resolver, tree, inner[0], MODULE);
                }
            }
            if (lib == null || module == null) {
                return new String[] {"", "That folder doesn't have the native code: choose the recomp-android folder a PC made "
                                         + "(it holds " + LIBRARY + " and " + MODULE + ")."};
            }
            if (!folder.isDirectory() && !folder.mkdirs()) return new String[] {"", "Could not make the folder " + folder + "."};
            final long size = Long.parseLong(lib[1]);
            String why = copy(resolver, DocumentsContract.buildDocumentUriUsingTree(tree, lib[0]), new File(folder, LIBRARY),
                              size, progress);
            if (why.isEmpty()) {
                why = copy(resolver, DocumentsContract.buildDocumentUriUsingTree(tree, module[0]), new File(folder, MODULE), -1, null);
            }
            return why.isEmpty() ? new String[] {folder.getPath(), ""} : new String[] {"", why};
        } catch (RuntimeException e) {
            return new String[] {"", "The folder could not be read: " + e.getMessage()};
        }
    }

    /** A child of a tree's document by its name: {its document id, its size}, or null */
    private static String[] child(ContentResolver resolver, Uri tree, String parent, String name) {
        final Uri children = DocumentsContract.buildChildDocumentsUriUsingTree(tree, parent);
        try (Cursor c = resolver.query(children, new String[] {DocumentsContract.Document.COLUMN_DOCUMENT_ID,
                                                               DocumentsContract.Document.COLUMN_DISPLAY_NAME,
                                                               DocumentsContract.Document.COLUMN_SIZE}, null, null, null)) {
            while (c != null && c.moveToNext()) {
                if (name.equals(c.getString(1))) return new String[] {c.getString(0), c.isNull(2) ? "-1" : Long.toString(c.getLong(2))};
            }
        }
        return null;
    }

    /** A document's contents into `to` (by way of a .copying file beside it): "" when done, else why not */
    private static String copy(ContentResolver resolver, Uri uri, File to, long size, Progress progress) {
        final File part = new File(to.getPath() + ".copying");
        try (InputStream in = resolver.openInputStream(uri); OutputStream out = new FileOutputStream(part)) {
            if (in == null) return "The file could not be opened.";
            final byte[] buf = new byte[1 << 20];
            long done = 0, told = 0;
            for (int n; (n = in.read(buf)) > 0;) {
                out.write(buf, 0, n);
                done += n;
                if (progress != null && done - told >= (8L << 20)) {
                    told = done;
                    progress.at(done, size);
                }
            }
            if (progress != null) progress.at(done, size);
        } catch (IOException | SecurityException e) {
            part.delete();
            return "The file could not be copied: " + e.getMessage();
        }
        if (to.exists() && !to.delete()) {
            part.delete();
            return "Could not replace " + to + ".";
        }
        if (!part.renameTo(to)) {
            part.delete();
            return "Could not put the file in place: " + to + ".";
        }
        return "";
    }
}
