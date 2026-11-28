// SPDX-License-Identifier: Apache-2.0
package com.yg.storageisolation.zygisk;

import android.content.ContentResolver;
import android.database.AbstractCursor;
import android.database.ContentObserver;
import android.database.Cursor;
import android.database.StaleDataException;
import android.net.Uri;
import android.os.Bundle;
import java.util.ArrayList;
import java.util.List;

/** Owns a provider cursor and exposes only authorized rows and requested columns. */
public final class DocumentCursor extends AbstractCursor {
    public interface Access {
        boolean allow(String documentId, String mimeType);
    }

    public static final class NativeAccess implements Access {
        public final int kind;
        public NativeAccess(int kind) { this.kind = kind; }
        @Override public native boolean allow(String documentId, String mimeType);
    }

    private final Cursor source;
    private final Access access;
    private final String[] columns;
    private final int[] sourceColumns;
    private int[] rows;

    // The internal source must include document_id and mime_type, even when the
    // caller omitted them. Its CursorWindow is deliberately never exposed.
    public DocumentCursor(Cursor source, String[] projection, Access access) {
        this.source = source;
        this.access = access;
        columns = (projection == null ? source.getColumnNames() : projection).clone();
        sourceColumns = new int[columns.length];
        try {
            for (int i = 0; i < columns.length; ++i) sourceColumns[i] = source.getColumnIndexOrThrow(columns[i]);
            rebuild();
        } catch (RuntimeException error) {
            close();
            throw error;
        }
    }

    private void rebuild() {
        int idColumn = source.getColumnIndexOrThrow("document_id");
        int mimeColumn = source.getColumnIndex("mime_type");
        boolean roots = source.getColumnIndex("root_id") != -1;
        if (mimeColumn == -1 && !roots) throw new IllegalArgumentException("Document cursor has no mime_type");
        ArrayList<Integer> accepted = new ArrayList<>();
        int count = source.getCount();
        for (int i = 0; i < count; ++i) {
            if (!source.moveToPosition(i)) throw new StaleDataException("Document cursor changed during filtering");
            if (!source.isNull(idColumn) && access.allow(source.getString(idColumn),
                    mimeColumn == -1 ? "vnd.android.document/directory" : source.getString(mimeColumn))) accepted.add(i);
        }
        int[] next = new int[accepted.size()];
        for (int i = 0; i < next.length; ++i) next[i] = accepted.get(i);
        rows = next;
        mPos = -1;
        source.moveToPosition(-1);
    }

    private int column(int index) {
        checkPosition();
        if (index < 0 || index >= sourceColumns.length) throw new IllegalArgumentException("Invalid document column");
        return sourceColumns[index];
    }

    @Override public int getCount() { return rows.length; }
    @Override public String[] getColumnNames() { return columns.clone(); }
    @Override public boolean onMove(int oldPosition, int newPosition) { return source.moveToPosition(rows[newPosition]); }
    @Override public String getString(int column) { return source.getString(column(column)); }
    @Override public short getShort(int column) { return source.getShort(column(column)); }
    @Override public int getInt(int column) { return source.getInt(column(column)); }
    @Override public long getLong(int column) { return source.getLong(column(column)); }
    @Override public float getFloat(int column) { return source.getFloat(column(column)); }
    @Override public double getDouble(int column) { return source.getDouble(column(column)); }
    @Override public byte[] getBlob(int column) { return source.getBlob(column(column)); }
    @Override public int getType(int column) { return source.getType(column(column)); }
    @Override public boolean isNull(int column) { return source.isNull(column(column)); }
    @Override public Bundle getExtras() { return source.getExtras(); }
    @Override public Bundle respond(Bundle extras) { return source.respond(extras); }
    @Override public Uri getNotificationUri() { return source.getNotificationUri(); }
    @Override public List<Uri> getNotificationUris() { return source.getNotificationUris(); }
    @Override public void setNotificationUri(ContentResolver resolver, Uri uri) { source.setNotificationUri(resolver, uri); }
    @Override public void setNotificationUris(ContentResolver resolver, List<Uri> uris) { source.setNotificationUris(resolver, uris); }
    @Override public void registerContentObserver(ContentObserver observer) { source.registerContentObserver(observer); }
    @Override public void unregisterContentObserver(ContentObserver observer) { source.unregisterContentObserver(observer); }

    @Override public boolean requery() {
        if (isClosed() || !source.requery()) return false;
        rebuild();
        return super.requery();
    }

    @Override public void deactivate() {
        try { source.deactivate(); } finally { super.deactivate(); }
    }

    @Override public void close() {
        if (isClosed()) return;
        try { source.close(); } finally { super.close(); }
    }
}
