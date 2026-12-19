// SPDX-License-Identifier: GPL-3.0-or-later

package dev.idroid.panel;

import android.content.ContentResolver;
import android.content.Context;
import android.database.Cursor;
import android.net.Uri;
import android.provider.DocumentsContract;

import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.nio.charset.StandardCharsets;
import java.util.ArrayList;
import java.util.HashMap;
import java.util.List;
import java.util.Map;

/**
 * The firmware the app has, copied out of the app's own directory and back into it: the app's
 * files go when it is uninstalled, and the firmware is gigabytes from Apple's servers. The user
 * picks the directory (the storage they want it in), and the app copies what it has there, with a
 * note of what it is and where it came from, so that an installation after an uninstall needs no
 * download.
 *
 * The directory is the one the storage's own picker gives (SAF), so no permission is needed and
 * the user chooses where it goes.
 */
final class FirmwareBackup {
    /** The note beside the files: what they are and where they came from. */
    static final String NOTE = "firmware-info.txt";

    private FirmwareBackup() {}

    /** The directory inside the one the user picked, for the device. */
    static String folder(Device d) {
        return "iDroid-" + d.model.replace(',', '_');
    }

    /** The files the app has for the device: the members it downloaded, whole and checked. */
    static List<File> have(Context c) {
        List<File> out = new ArrayList<>();
        File[] files = FirmwareDownload.dir(c).listFiles();
        if (files == null) return out;
        for (File f : files)
            if (f.isFile() && f.length() > 0 && !f.getName().endsWith(".part")
                    && !f.getName().endsWith(".part.chunks") && !f.getName().endsWith(".inflated"))
                out.add(f);
        return out;
    }

    /** How many bytes the files take. */
    static long bytes(List<File> files) {
        long n = 0;
        for (File f : files) n += f.length();
        return n;
    }

    /**
     * Copies the firmware the app has into the directory the user picked. Returns the path of the
     * directory it made.
     */
    static String backup(Context c, Device d, Uri tree) throws IOException {
        List<File> files = have(c);
        if (files.isEmpty()) throw new IOException("the app has no firmware for " + d.name);
        ContentResolver r = c.getContentResolver();
        Uri dir = mkdir(r, tree, dirOf(r, tree), folder(d));
        for (File f : files) copy(f, r.openOutputStream(create(r, dir, f.getName()), "wt"));
        write(r, create(r, dir, NOTE), note(d, files).getBytes(StandardCharsets.UTF_8));
        return dir.toString();
    }

    /**
     * Copies the firmware back from the directory the user picked into the app's own directory,
     * where the installer takes it. Returns how many files were copied.
     */
    static int restore(Context c, Device d, Uri tree) throws IOException {
        ContentResolver r = c.getContentResolver();
        Uri picked = dirOf(r, tree);
        Uri dir = find(r, tree, picked, folder(d));
        if (dir == null) dir = picked;  // the files may be in the directory itself
        if (dir == null) throw new IOException("that folder cannot be read");
        Map<String, Uri> there = children(r, tree, dir);
        File to = FirmwareDownload.dir(c);
        if (!to.exists() && !to.mkdirs()) throw new IOException("cannot make " + to);
        int n = 0;
        for (String member : d.members) {
            String name = member.substring(member.lastIndexOf('/') + 1);
            Uri src = there.get(name);
            if (src == null) continue;
            File dst = new File(to, name);
            try (InputStream in = r.openInputStream(src); OutputStream out = new FileOutputStream(dst)) {
                if (in == null) throw new IOException("cannot read " + name);
                copy(in, out);
            }
            n++;
        }
        if (n == 0) throw new IOException("no firmware in that directory");
        return n;
    }

    /** What the note says: what the files are and where they came from. */
    private static String note(Device d, List<File> files) {
        StringBuilder b = new StringBuilder();
        b.append("iDroid's firmware for ").append(d.name).append(" (").append(d.model).append(")\n");
        b.append(d.system).append(" ").append(d.version).append(" (").append(d.build).append(")\n");
        b.append("From Apple's servers: ").append(d.ipswUrl).append("\n");
        b.append("Copied on ").append(new java.text.SimpleDateFormat("yyyy-MM-dd HH:mm", java.util.Locale.US)
                .format(new java.util.Date())).append("\n\n");
        for (File f : files) b.append(f.getName()).append("  ").append(f.length()).append(" bytes\n");
        b.append("\nPut this directory back with the app's Settings: \"Restore the firmware\".\n");
        return b.toString();
    }

    // ---- the storage's own tree, through its provider --------------------------------------------

    private static String docId(Uri tree) {
        String id = DocumentsContract.getTreeDocumentId(tree);
        return id == null ? "" : id;
    }

    /**
     * The directory the files go in. The tree a picker gives names a document, and some pickers
     * name one that is not a directory (the last one that was used, say), so the directory is
     * looked for: the named document when it is one, else its parent.
     */
    private static Uri dirOf(ContentResolver r, Uri tree) {
        String id = docId(tree);
        if (id.isEmpty()) return null;
        Uri doc = DocumentsContract.buildDocumentUriUsingTree(tree, id);
        if (isDirectory(r, doc)) return doc;
        String parent = parentId(DocumentsContract.getDocumentId(doc));
        if (parent == null || parent.equals(id)) return null;
        Uri up = DocumentsContract.buildDocumentUriUsingTree(tree, parent);
        return isDirectory(r, up) ? up : null;
    }

    /** The document's parent: "primary:Download/sub" is in "primary:Download". */
    private static String parentId(String id) {
        if (id == null) return null;
        int colon = id.indexOf(':');
        int slash = id.indexOf('/', colon + 1);
        if (slash < 0) return null;
        return id.substring(0, slash);
    }

    /** Whether a document is a directory. */
    private static boolean isDirectory(ContentResolver r, Uri doc) {
        try (Cursor c = r.query(doc, new String[] {DocumentsContract.Document.COLUMN_MIME_TYPE},
                null, null, null)) {
            if (c == null || !c.moveToFirst()) return false;
            String mime = c.getString(0);
            return mime != null && mime.contains("directory");
        } catch (RuntimeException e) {
            return false;
        }
    }

    private static Uri parent(Uri tree) {
        return DocumentsContract.buildDocumentUriUsingTree(tree, docId(tree));
    }

    /** The children of a document in the tree, by name. */
    private static Map<String, Uri> children(ContentResolver r, Uri tree, Uri parent) {
        Map<String, Uri> out = new HashMap<>();
        String parentDocument = docId(tree);
        try {
            parentDocument = DocumentsContract.getDocumentId(parent);
        } catch (RuntimeException e) {
            // the tree's own id
        }
        Uri children = DocumentsContract.buildChildDocumentsUriUsingTree(tree, parentDocument);
        try (Cursor c = r.query(children, new String[] {
                DocumentsContract.Document.COLUMN_DISPLAY_NAME, DocumentsContract.Document.COLUMN_DOCUMENT_ID,
                DocumentsContract.Document.COLUMN_MIME_TYPE}, null, null, null)) {
            if (c == null) return out;
            while (c.moveToNext()) {
                String name = c.getString(0);
                String id = c.getString(1);
                if (name == null || id == null) continue;
                out.put(name, DocumentsContract.buildDocumentUriUsingTree(tree, id));
            }
        }
        return out;
    }

    /** The child of the directory with that name, or null. */
    private static Uri find(ContentResolver r, Uri tree, Uri dir, String name) {
        if (dir == null) return null;
        Map<String, Uri> there = children(r, tree, dir);
        return there.get(name);
    }

    /** A new document in the directory, or the one already there. */
    private static Uri mkdir(ContentResolver r, Uri tree, Uri dir, String name) throws IOException {
        if (dir == null) throw new IOException("that folder cannot be written to");
        Uri there = find(r, tree, dir, name);
        if (there != null) return there;
        return create(r, dir, name);
    }

    /** A new document in a parent, with the name given. */
    private static Uri create(ContentResolver r, Uri parent, String name) throws IOException {
        Uri made = DocumentsContract.createDocument(r, parent, "application/octet-stream", name);
        if (made == null) throw new IOException("cannot make " + name);
        return made;
    }

    private static void write(ContentResolver r, Uri uri, byte[] bytes) throws IOException {
        try (OutputStream out = r.openOutputStream(uri, "wt")) {
            if (out == null) throw new IOException("cannot write " + uri);
            out.write(bytes);
        }
    }

    private static void copy(File from, OutputStream out) throws IOException {
        if (out == null) throw new IOException("cannot write the copy of " + from.getName());
        try (InputStream in = new FileInputStream(from)) {
            copy(in, out);
        }
    }

    private static void copy(InputStream in, OutputStream out) throws IOException {
        byte[] buf = new byte[1 << 20];
        int n;
        while ((n = in.read(buf)) > 0) out.write(buf, 0, n);
        out.flush();
    }
}
