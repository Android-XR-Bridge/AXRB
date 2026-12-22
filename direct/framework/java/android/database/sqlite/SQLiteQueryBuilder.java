package android.database.sqlite;

import android.content.ContentValues;
import android.database.Cursor;
import android.database.DatabaseUtils;
import android.os.CancellationSignal;
import android.text.TextUtils;
import java.util.ArrayList;
import java.util.Collection;
import java.util.Map;
import java.util.Set;
import java.util.regex.Pattern;

/** Puts SELECT statements together. */
public class SQLiteQueryBuilder {
    private static final Pattern AGGREGATION = Pattern.compile("(?i)(AVG|COUNT|MAX|MIN|SUM|TOTAL|GROUP_CONCAT)\\((.+)\\)");

    private Map<String, String> mProjectionMap;
    private Collection<Pattern> mProjectionGreylist;
    private String mTables = "";
    private StringBuilder mWhereClause;
    private boolean mDistinct;
    private SQLiteDatabase.CursorFactory mFactory;
    private boolean mStrict;
    private boolean mStrictColumns;
    private boolean mStrictGrammar;

    public void setDistinct(boolean distinct) {
        mDistinct = distinct;
    }

    public boolean isDistinct() {
        return mDistinct;
    }

    public String getTables() {
        return mTables;
    }

    public void setTables(String inTables) {
        mTables = inTables;
    }

    private StringBuilder where() {
        if (mWhereClause == null) mWhereClause = new StringBuilder();
        return mWhereClause;
    }

    public void appendWhere(CharSequence inWhere) {
        where().append(inWhere);
    }

    public void appendWhereEscapeString(String inWhere) {
        DatabaseUtils.appendEscapedSQLString(where(), inWhere);
    }

    public void appendWhereStandalone(CharSequence inWhere) {
        if (where().length() > 0) mWhereClause.append(" AND ");
        mWhereClause.append('(').append(inWhere).append(')');
    }

    public void setProjectionMap(Map<String, String> columnMap) {
        mProjectionMap = columnMap;
    }

    public Map<String, String> getProjectionMap() {
        return mProjectionMap;
    }

    public void setProjectionGreylist(Collection<Pattern> projectionGreylist) {
        mProjectionGreylist = projectionGreylist;
    }

    public Collection<Pattern> getProjectionGreylist() {
        return mProjectionGreylist;
    }

    public void setCursorFactory(SQLiteDatabase.CursorFactory factory) {
        mFactory = factory;
    }

    public SQLiteDatabase.CursorFactory getCursorFactory() {
        return mFactory;
    }

    public void setStrict(boolean strict) {
        mStrict = strict;
    }

    public boolean isStrict() {
        return mStrict;
    }

    public void setStrictColumns(boolean strictColumns) {
        mStrictColumns = strictColumns;
    }

    public boolean isStrictColumns() {
        return mStrictColumns;
    }

    public void setStrictGrammar(boolean strictGrammar) {
        mStrictGrammar = strictGrammar;
    }

    public boolean isStrictGrammar() {
        return mStrictGrammar;
    }

    private static void appendClause(StringBuilder s, String name, String clause) {
        if (!TextUtils.isEmpty(clause)) s.append(name).append(clause);
    }

    public static String buildQueryString(boolean distinct, String tables, String[] columns, String where, String groupBy, String having,
            String orderBy, String limit) {
        if (TextUtils.isEmpty(groupBy) && !TextUtils.isEmpty(having)) {
            throw new IllegalArgumentException("HAVING clauses are only permitted when using a groupBy clause");
        }
        final StringBuilder query = new StringBuilder(120).append("SELECT ");
        if (distinct) query.append("DISTINCT ");
        if (columns != null && columns.length != 0) {
            appendColumns(query, columns);
        } else {
            query.append("* ");
        }
        query.append("FROM ").append(tables);
        appendClause(query, " WHERE ", where);
        appendClause(query, " GROUP BY ", groupBy);
        appendClause(query, " HAVING ", having);
        appendClause(query, " ORDER BY ", orderBy);
        appendClause(query, " LIMIT ", limit);
        return query.toString();
    }

    public static void appendColumns(StringBuilder s, String[] columns) {
        boolean first = true;
        for (String column : columns) {
            if (column == null) continue;
            s.append(first ? "" : ", ").append(column);
            first = false;
        }
        s.append(' ');
    }

    public Cursor query(SQLiteDatabase db, String[] projectionIn, String selection, String[] selectionArgs, String groupBy, String having,
            String sortOrder) {
        return query(db, projectionIn, selection, selectionArgs, groupBy, having, sortOrder, null, null);
    }

    public Cursor query(SQLiteDatabase db, String[] projectionIn, String selection, String[] selectionArgs, String groupBy, String having,
            String sortOrder, String limit) {
        return query(db, projectionIn, selection, selectionArgs, groupBy, having, sortOrder, limit, null);
    }

    public Cursor query(SQLiteDatabase db, String[] projectionIn, String selection, String[] selectionArgs, String groupBy, String having,
            String sortOrder, String limit, CancellationSignal cancellationSignal) {
        if (mTables == null) return null;
        // A selection that closes our parenthesis and opens another would not
        // compile on its own.
        if (mStrict && !TextUtils.isEmpty(selection)) {
            db.validateSql(buildQuery(projectionIn, selection, groupBy, having, sortOrder, limit), cancellationSignal);
        }
        final String sql = buildQuery(projectionIn, mStrict ? wrap(selection) : selection, groupBy, having, sortOrder, limit);
        return db.rawQueryWithFactory(mFactory, sql, selectionArgs, SQLiteDatabase.findEditTable(mTables), cancellationSignal);
    }

    private static String wrap(String clause) {
        return TextUtils.isEmpty(clause) ? clause : "(" + clause + ")";
    }

    public long insert(SQLiteDatabase db, ContentValues values) {
        return db.insertOrThrow(mTables, null, values);
    }

    public int update(SQLiteDatabase db, ContentValues values, String selection, String[] selectionArgs) {
        return db.update(mTables, values, computeWhere(mStrict ? wrap(selection) : selection), selectionArgs);
    }

    public int delete(SQLiteDatabase db, String selection, String[] selectionArgs) {
        return db.delete(mTables, computeWhere(mStrict ? wrap(selection) : selection), selectionArgs);
    }

    private String computeWhere(String selection) {
        final boolean own = mWhereClause != null && mWhereClause.length() > 0;
        if (!own) return TextUtils.isEmpty(selection) ? null : "(" + selection + ")";
        return "(" + mWhereClause + ")" + (TextUtils.isEmpty(selection) ? "" : " AND (" + selection + ")");
    }

    public String buildQuery(String[] projectionIn, String selection, String groupBy, String having, String sortOrder, String limit) {
        return buildQueryString(mDistinct, mTables, computeProjection(projectionIn), computeWhere(selection), groupBy, having, sortOrder, limit);
    }

    @Deprecated
    public String buildQuery(String[] projectionIn, String selection, String[] selectionArgs, String groupBy, String having, String sortOrder,
            String limit) {
        return buildQuery(projectionIn, selection, groupBy, having, sortOrder, limit);
    }

    public String buildUnionSubQuery(String typeDiscriminatorColumn, String[] unionColumns, Set<String> columnsPresentInTable,
            int computedColumnsOffset, String typeDiscriminatorValue, String selection, String groupBy, String having) {
        final String[] projection = new String[unionColumns.length];
        for (int i = 0; i < unionColumns.length; i++) {
            final String column = unionColumns[i];
            if (column.equals(typeDiscriminatorColumn)) {
                projection[i] = "'" + typeDiscriminatorValue + "' AS " + typeDiscriminatorColumn;
            } else if (i <= computedColumnsOffset || columnsPresentInTable.contains(column)) {
                projection[i] = column;
            } else {
                projection[i] = "NULL AS " + column;
            }
        }
        return buildQuery(projection, selection, groupBy, having, null, null);
    }

    @Deprecated
    public String buildUnionSubQuery(String typeDiscriminatorColumn, String[] unionColumns, Set<String> columnsPresentInTable,
            int computedColumnsOffset, String typeDiscriminatorValue, String selection, String[] selectionArgs, String groupBy, String having) {
        return buildUnionSubQuery(typeDiscriminatorColumn, unionColumns, columnsPresentInTable, computedColumnsOffset, typeDiscriminatorValue,
                selection, groupBy, having);
    }

    public String buildUnionQuery(String[] subQueries, String sortOrder, String limit) {
        final StringBuilder query = new StringBuilder(TextUtils.join(mDistinct ? " UNION " : " UNION ALL ", subQueries));
        appendClause(query, " ORDER BY ", sortOrder);
        appendClause(query, " LIMIT ", limit);
        return query.toString();
    }

    private String[] computeProjection(String[] projectionIn) {
        if (projectionIn != null && projectionIn.length > 0) {
            final String[] projection = new String[projectionIn.length];
            for (int i = 0; i < projection.length; i++) projection[i] = computeColumn(projectionIn[i]);
            return projection;
        }
        if (mProjectionMap == null) return null;
        final ArrayList<String> all = new ArrayList<>();
        for (Map.Entry<String, String> column : mProjectionMap.entrySet()) {
            if (!column.getKey().equals("_count")) all.add(column.getValue());
        }
        return all.toArray(new String[0]);
    }

    private String computeColumn(String column) {
        if (mProjectionMap == null) return column;
        final String mapped = mProjectionMap.get(column);
        if (mapped != null) return mapped;
        final java.util.regex.Matcher aggregation = AGGREGATION.matcher(column);
        if (aggregation.matches()) {
            final String inner = mProjectionMap.get(aggregation.group(2));
            if (inner != null) return aggregation.group(1) + "(" + inner + ") AS " + column.replaceAll("[^A-Za-z0-9_]", "_");
        }
        if (!mStrict && (column.contains(" AS ") || column.contains(" as "))) return column;
        if (mProjectionGreylist != null) {
            for (Pattern p : mProjectionGreylist) if (p.matcher(column).matches()) return column;
        }
        throw new IllegalArgumentException("Invalid column " + column);
    }
}
