/*
 * Written for this project, with the parser of kXML 2, which Android uses, as the
 * measure: the events, most error texts and a few lines are the same. Its notice:
 *
 * Copyright (c) 2002,2003, Stefan Haustein, Oberhausen, Rhld., Germany
 *
 * Permission is hereby granted, free of charge, to any person obtaining a copy
 * of this software and associated documentation files (the "Software"), to deal
 * in the Software without restriction, including without limitation the rights
 * to use, copy, modify, merge, publish, distribute, sublicense, and/or
 * sell copies of the Software, and to permit persons to whom the Software is
 * furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in
 * all copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
 * AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
 * LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING
 * FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS
 * IN THE SOFTWARE.
 */
package com.axrb.runtime;

import android.util.Xml;
import java.io.ByteArrayInputStream;
import java.io.ByteArrayOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.InputStreamReader;
import java.io.Reader;
import java.io.SequenceInputStream;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.HashMap;
import java.util.LinkedHashMap;
import java.util.List;
import java.util.Map;
import java.util.regex.Matcher;
import java.util.regex.Pattern;
import org.xmlpull.v1.XmlPullParser;
import org.xmlpull.v1.XmlPullParserException;

/**
 * The parser behind Xml.newPullParser(). As Android's it does not validate, takes a document that ends early for ended,
 * and never reads anything outside of the document: entities that name a file or an address are empty.
 */
public final class XmlTextParser implements XmlPullParser {
    private static final Map<String, String> BUILT_IN = Map.of("lt", "<", "gt", ">", "amp", "&", "apos", "'", "quot", "\"");
    /** Characters that may come from entities, which a small document can multiply without end. */
    private static final int MOST_FROM_ENTITIES = 50_000_000;

    // The document type's declarations, once its comments are gone.
    private static final Pattern ASIDES = Pattern.compile("<!--.*?-->|<\\?.*?\\?>", Pattern.DOTALL);
    private static final Pattern EXTERNAL = Pattern.compile("\\s*[^\\s\\[]+\\s+(SYSTEM|PUBLIC)\\s.*", Pattern.DOTALL);
    private static final Pattern ENTITY = Pattern.compile("<!ENTITY\\s+([^\\s%]+)\\s+(?:\"([^\"]*)\"|'([^']*)'|(?:SYSTEM|PUBLIC)\\s[^>]*)\\s*>");
    private static final Pattern ATTRIBUTES = Pattern.compile("<!ATTLIST\\s+(\\S+)((?:[^>\"']++|\"[^\"]*+\"|'[^']*+')*+)>");
    private static final Pattern ATTRIBUTE = Pattern.compile(
            "([^\\s\"'#(]+)\\s+(?:(?:NOTATION\\s*)?\\([^)]*\\)|[A-Z]+)\\s*(?:#REQUIRED|#IMPLIED|(?:#FIXED\\s*)?(\"[^\"]*\"|'[^']*'))");
    private static final Pattern CHARACTER = Pattern.compile("&(#x?\\w+);");

    private Reader reader;
    private String encoding;
    private Object location;
    private boolean namespaces;
    private boolean doctype;
    private boolean relaxed;
    private final Map<String, String> declaration = new HashMap<>();
    private Map<String, String> entities;
    private Map<String, Map<String, String>> defaults;  // element -> attribute -> value, in quotes
    private boolean external;  // more may be declared outside of the document

    /** Where to go on when an entity's text is read. */
    private record Source(char[] buffer, int at, int end, Source outer, int level) {}

    private char[] buffer = new char[8192];
    private int at;
    private int end;
    private Source outer;
    private int fromEntities;
    private int line;  // of the document's buffer[0], from 0
    private int column;

    private int type;
    private boolean tokens;  // the last call was nextToken(), which leaves unknown entities as they are
    private boolean started;
    private boolean rootSeen;
    private final StringBuilder collected = new StringBuilder();
    private String text;
    private String mistake;  // the first one FEATURE_RELAXED let pass
    private boolean white;  // as on Android, whatever a CDATA section holds
    private String name;
    private String prefix;
    private String namespace;
    private boolean empty;  // <a/>: its end is still to be reported
    private int attributeCount = -1;
    private String[] attributes = new String[32];  // namespace, prefix, name, value
    private int depth;
    private String[] open = new String[32];  // namespace, prefix, name, name as written
    private int[] declaredAt = new int[8];  // depth -> number of declared namespaces
    private final List<String> declared = new ArrayList<>();  // prefix, address
    private final String[] names = new String[256];  // the same few come again and again

    // Characters --------------------------------------------------------------------

    /** Whether `count` characters are there from `at` on. Asks for no more than that: the rest may come much later. */
    private boolean ensure(int count) throws IOException {
        while (end - at < count) {
            if (outer != null) {
                if (at < end) return false;
                buffer = outer.buffer;
                at = outer.at;
                end = outer.end;
                outer = outer.outer;
                continue;
            }
            if (at > 0) {
                final int[] position = position();
                line = position[0];
                column = position[1];
                System.arraycopy(buffer, at, buffer, 0, end -= at);
                at = 0;
            } else if (end == buffer.length) {
                buffer = Arrays.copyOf(buffer, end * 2);
            }
            final int n = reader.read(buffer, end, buffer.length - end);
            if (n < 0) return false;
            end += n;
        }
        return true;
    }

    private boolean starts(String with) throws IOException {
        if (!ensure(with.length())) return false;
        for (int i = 0; i < with.length(); i++) if (buffer[at + i] != with.charAt(i)) return false;
        return true;
    }

    /** Line and column in the document, from 0; in an entity, of what follows it. */
    private int[] position() {
        Source s = new Source(buffer, at, end, outer, 0);
        while (s.outer != null) s = s.outer;
        final int[] result = {line, column};
        for (int i = 0; i < s.at; i++) {
            if (s.buffer[i] == '\n') {
                result[0]++;
                result[1] = 0;
            } else {
                result[1]++;
            }
        }
        return result;
    }

    private void enter(String entity) throws XmlPullParserException {
        fromEntities += entity.length() + 1;
        final int level = outer == null ? 1 : outer.level + 1;
        if (fromEntities > MOST_FROM_ENTITIES || level > 1000) throw wrong("too much text from entities");  // or one that contains itself
        outer = new Source(buffer, at, end, outer, level);
        buffer = entity.toCharArray();
        at = 0;
        end = buffer.length;
    }

    private XmlPullParserException wrong(String what) {
        return new XmlPullParserException(what, this, null);
    }

    /** What FEATURE_RELAXED lets pass; nextToken() tells it as a comment. */
    private void strict(String what) throws XmlPullParserException {
        if (!relaxed) throw wrong(what);
        if (mistake == null) mistake = "Error: " + what;
    }

    private void skipSpace() throws IOException {
        while (ensure(1) && buffer[at] <= ' ') at++;
    }

    private void expect(char c) throws XmlPullParserException, IOException {
        final boolean there = ensure(1);
        if (there && buffer[at] == c) at++;
        else strict("expected: '" + c + "' actual: " + (there ? "'" + buffer[at] + "'" : "the end"));
    }

    /** Goes on behind the delimiter; collects what is before it if `keep`. */
    private void until(String delimiter, boolean keep) throws XmlPullParserException, IOException {
        final char first = delimiter.charAt(0);
        while (ensure(1)) {
            final int from = at;
            while (at < end && buffer[at] != first) at++;
            if (keep) collected.append(buffer, from, at - from);
            if (at == end) continue;
            if (starts(delimiter)) {
                at += delimiter.length();
                return;
            }
            if (keep) collected.append(first);
            at++;
        }
        strict("Unexpected EOF");
    }

    private String readName() throws XmlPullParserException, IOException {
        int length = 0, hash = 0;
        while (ensure(length + 1)) {
            final char c = buffer[at + length];
            final boolean letter = c >= 'a' && c <= 'z' || c >= 'A' && c <= 'Z' || c == '_' || c == ':' || c >= 0xc0;
            if (!letter && (length == 0 ? !relaxed : (c < '0' || c > '9') && c != '-' && c != '.' && c != 0xb7)) break;
            hash = hash * 31 + c;
            length++;
        }
        if (length == 0) strict("name expected");
        final int slot = (hash ^ hash >>> 8) & 255;
        final String known = names[slot];
        final boolean same = known != null && known.length() == length && known.contentEquals(java.nio.CharBuffer.wrap(buffer, at, length));
        final String result = same ? known : (names[slot] = new String(buffer, at, length));
        at += length;
        return result;
    }

    /** Appends what the reference at `at` stands for, or goes on in its text if that is markup. */
    private void reference(StringBuilder out, boolean token) throws XmlPullParserException, IOException {
        final int start = out.length();
        do {
            out.append(buffer[at++]);
            if (!ensure(1) || buffer[at] != ';' && buffer[at] != '#' && buffer[at] != '-' && buffer[at] != '.' && buffer[at] != '_' && buffer[at] != ':'
                    && buffer[at] < 128 && !Character.isLetterOrDigit(buffer[at])) {
                strict("unterminated entity ref");
                return;  // as it is
            }
        } while (buffer[at] != ';');
        at++;
        final String code = out.substring(start + 1);
        out.setLength(start);
        if (token) name = code;
        final String value;
        if (code.startsWith("#")) {
            value = character(code);
        } else if (BUILT_IN.containsKey(code)) {
            value = BUILT_IN.get(code);
        } else if (entities != null && entities.containsKey(code)) {
            value = entities.get(code);
            if (doctype) {
                enter(value);
                return;
            }
        } else if (external) {
            return;
        } else {
            out.append('&').append(code).append(';');
            if (token) type = -ENTITY_REF;  // no text, but no error either
            else if (!tokens) strict("unresolved: &" + code + ";");
            return;
        }
        out.append(value);
    }

    private static String character(String code) throws XmlPullParserException {
        try {
            return Character.toString(code.startsWith("#x") ? Integer.parseInt(code.substring(2), 16) : Integer.parseInt(code.substring(1)));
        } catch (IllegalArgumentException e) {
            throw new XmlPullParserException("Invalid character reference: &" + code);
        }
    }

    /** Text up to markup, and up to a reference if `token`. */
    private void readText(boolean token) throws XmlPullParserException, IOException {
        while (ensure(1)) {
            final int from = at;
            char c = 0;
            while (at < end && (c = buffer[at]) != '<' && c != '&' && c != '\r' && c != ']') {
                if (c > ' ') white = false;
                at++;
            }
            collected.append(buffer, from, at - from);
            if (at == end) continue;
            if (c == '<' || c == '&' && token) return;
            if (c == '\r') {
                at++;
                if (!ensure(1) || buffer[at] != '\n') collected.append('\n');
                continue;
            }
            white = false;
            if (c == '&') {
                reference(collected, false);
            } else {
                if (starts("]]>")) strict("Illegal: \"]]>\" outside CDATA section");
                collected.append(c);
                at++;
            }
        }
    }

    private String readValue() throws XmlPullParserException, IOException {
        char quote = ensure(1) ? buffer[at] : 0;
        if (quote == '"' || quote == '\'') {
            at++;
        } else {
            strict("attr value delimiter missing!");
            quote = ' ';
        }
        final Source source = outer;  // a quote in an entity is text
        final StringBuilder out = new StringBuilder();
        while (ensure(1)) {
            final int from = at;
            char c = 0;
            while (at < end && (c = buffer[at]) != quote && c != '<' && c != '&' && c != '\r' && c != '\n' && (quote != ' ' || c > ' ' && c != '>')) at++;
            out.append(buffer, from, at - from);
            if (at == end) continue;
            if (quote == ' ' && (c <= ' ' || c == '>')) break;
            if (c == '&') {
                reference(out, false);
                continue;
            }
            at++;
            if (c == quote && outer == source) break;
            if (c == '<') strict("Illegal: \"<\" inside attribute value");
            if (c == '\r' && ensure(1) && buffer[at] == '\n') at++;
            out.append(c == '\r' || c == '\n' ? ' ' : c);
        }
        return out.toString();
    }

    // Markup ------------------------------------------------------------------------

    private int peek() throws XmlPullParserException, IOException {
        if (!ensure(1)) return END_DOCUMENT;
        if (buffer[at] == '&') return ENTITY_REF;
        if (buffer[at] != '<') return TEXT;
        if (!ensure(2)) throw wrong("Dangling <");
        return switch (buffer[at + 1]) {
            case '/' -> END_TAG;
            case '?' -> PROCESSING_INSTRUCTION;
            case '!' -> {
                if (starts("<!--")) yield COMMENT;
                if (starts("<![CDATA[")) yield CDSECT;
                if (starts("<!DOCTYPE")) yield DOCDECL;
                throw wrong("Unexpected <!");
            }
            default -> START_TAG;
        };
    }

    private int next(boolean token) throws XmlPullParserException, IOException {
        if (reader == null) throw wrong("setInput() must be called first.");
        tokens = token;
        if (type == END_TAG) {
            depth--;
            declared.subList(declaredAt[depth] * 2, declared.size()).clear();
        }
        if (empty) {
            empty = false;
            return type = END_TAG;
        }
        text = name = prefix = namespace = null;
        attributeCount = -1;
        white = true;
        collected.setLength(0);
        final String before = mistake;
        mistake = null;
        if (token && before != null) {
            text = before;
            return type = COMMENT;
        }
        while (true) {
            final int found = peek();
            if (found < TEXT && collected.length() > 0) {
                text = collected.toString();
                return type = TEXT;
            }
            type = found;
            switch (found) {
                case END_DOCUMENT:
                    return type;
                case START_TAG:
                    startTag();
                    return type;
                case END_TAG:
                    if (endTag()) return type;
                    continue;
                case ENTITY_REF:
                    if (token) {
                        reference(collected, true);
                        break;
                    }
                    // Part of the text.
                case TEXT:
                    readText(token);
                    if (depth == 0 && white) type = IGNORABLE_WHITESPACE;
                    break;
                case CDSECT:
                    at += 9;
                    until("]]>", true);
                    break;
                case COMMENT:
                    at += 4;
                    until(relaxed ? "-->" : "--", token);
                    if (!relaxed) expect('>');
                    break;
                case PROCESSING_INSTRUCTION:
                    if (xmlDeclaration()) continue;
                    at += 2;
                    until("?>", token);
                    break;
                default:
                    readDoctype(token);
            }
            started = true;
            if (depth == 0 && (Math.abs(type) == ENTITY_REF || type == TEXT || type == CDSECT)) throw wrong("Unexpected token");
            if (token) {
                final boolean known = type > 0;
                type = Math.abs(type);
                text = known ? collected.toString() : null;
                return type;
            }
            if (type == IGNORABLE_WHITESPACE) collected.setLength(0);
        }
    }

    private boolean xmlDeclaration() throws XmlPullParserException, IOException {
        if (!starts("<?xml ") && !starts("<?xml\n") && !starts("<?xml\r") && !starts("<?xml\t")) return false;
        if (started) strict("processing instructions must not start with xml");
        started = true;
        at += 5;
        for (skipSpace(); ensure(1) && buffer[at] != '?'; skipSpace()) {
            final String key = readName();
            skipSpace();
            expect('=');
            skipSpace();
            declaration.put(key, readValue());
        }
        expect('?');
        expect('>');
        if (!declaration.containsKey("version")) strict("version expected");
        if (declaration.containsKey("encoding")) encoding = declaration.get("encoding");
        return true;
    }

    private void startTag() throws XmlPullParserException, IOException {
        started = rootSeen = true;
        at++;
        final String raw = readName();
        name = raw;
        attributeCount = 0;
        while (true) {
            skipSpace();
            if (!ensure(1)) {
                strict("Unexpected EOF");
                break;
            }
            if (buffer[at] == '>') {
                at++;
                break;
            }
            if (buffer[at] == '/') {
                at++;
                empty = true;
                skipSpace();
                expect('>');
                break;
            }
            final String attribute = readName();
            skipSpace();
            if (ensure(1) && buffer[at] == '=') {
                at++;
                skipSpace();
                addAttribute(attribute, readValue());
            } else {
                strict("Attr.value missing f. " + attribute);
                addAttribute(attribute, attribute);
            }
        }
        if (depth * 4 == open.length) open = Arrays.copyOf(open, depth * 8);
        if (depth + 1 == declaredAt.length) declaredAt = Arrays.copyOf(declaredAt, depth * 2 + 2);
        depth++;
        namespace = NO_NAMESPACE;
        if (namespaces) resolveNamespaces();
        declaredAt[depth] = declared.size() / 2;
        final Map<String, String> more = defaults == null ? null : defaults.get(raw);
        if (more != null) {
            for (Map.Entry<String, String> e : more.entrySet()) {
                if (getAttributeValue(null, e.getKey()) != null) continue;
                enter(e.getValue());
                addAttribute(e.getKey(), readValue());
            }
        }
        final int i = (depth - 1) * 4;
        open[i] = namespace;
        open[i + 1] = prefix;
        open[i + 2] = name;
        open[i + 3] = raw;
    }

    private void addAttribute(String attribute, String value) {
        final int i = attributeCount++ * 4;
        if (i == attributes.length) attributes = Arrays.copyOf(attributes, i * 2);
        attributes[i] = NO_NAMESPACE;
        attributes[i + 1] = null;
        attributes[i + 2] = attribute;
        attributes[i + 3] = value;
    }

    private void resolveNamespaces() throws XmlPullParserException {
        int kept = 0;
        for (int i = 0; i < attributeCount * 4; i += 4) {
            final String attribute = attributes[i + 2], value = attributes[i + 3];
            if (attribute.equals("xmlns") || attribute.startsWith("xmlns:")) {
                final String of = attribute.length() == 5 ? null : attribute.substring(6);
                if (of != null && value.isEmpty()) strict("illegal empty namespace");
                declared.add(of);
                declared.add(value);
            } else {
                attributes[kept + 2] = attribute;
                attributes[kept + 3] = value;
                kept += 4;
            }
        }
        attributeCount = kept / 4;
        declaredAt[depth] = declared.size() / 2;
        for (int i = 0; i < kept; i += 4) {
            final int colon = attributes[i + 2].indexOf(':');
            if (colon < 0) continue;
            attributes[i + 1] = attributes[i + 2].substring(0, colon);
            attributes[i + 2] = attributes[i + 2].substring(colon + 1);
            attributes[i] = address(attributes[i + 1]);
        }
        final int colon = name.indexOf(':');
        if (colon >= 0) {
            prefix = name.substring(0, colon);
            name = name.substring(colon + 1);
        }
        namespace = address(prefix);
    }

    private String address(String of) throws XmlPullParserException {
        final String found = getNamespace(of);
        if (found == null && of != null) strict("undefined prefix: " + of);
        return found == null ? NO_NAMESPACE : found;
    }

    /** False if it closes nothing, which only FEATURE_RELAXED lets pass. */
    private boolean endTag() throws XmlPullParserException, IOException {
        at += 2;
        final String raw = name = readName();
        skipSpace();
        expect('>');
        if (depth == 0) {
            strict("read end tag " + raw + " with no tags open");
            return false;
        }
        final int i = (depth - 1) * 4;
        if (!raw.equals(open[i + 3])) {
            strict("expected: /" + open[i + 3] + " read: " + raw);
            return true;
        }
        namespace = open[i];
        prefix = open[i + 1];
        name = open[i + 2];
        return true;
    }

    private void readDoctype(boolean token) throws XmlPullParserException, IOException {
        at += 9;
        final int start = collected.length();
        for (int brackets = 0; ; ) {
            if (!ensure(1)) {
                strict("Unexpected EOF");
                break;
            }
            final char c = buffer[at];
            final String closing = c == '"' ? "\"" : c == '\'' ? "'" : starts("<!--") ? "-->" : starts("<?") ? "?>" : null;
            if (closing == null) at++;
            if (c == '>' && brackets == 0) break;
            if (c == '[') brackets++;
            if (c == ']') brackets--;
            if (closing != null && closing.length() > 1) {  // The delimiters may contain quotes' characters, not the other way round.
                until(closing, true);
                collected.append(closing);
            } else {
                collected.append(c);
                if (closing != null) {
                    at++;
                    until(closing, true);
                    collected.append(c);
                }
            }
        }
        skipSpace();
        final String declarations = ASIDES.matcher(collected.substring(start)).replaceAll("");
        if (!token) collected.setLength(start);
        if (rootSeen) throw wrong("Unexpected token");
        external = EXTERNAL.matcher(declarations).matches();
        if (doctype) {
            entities = new HashMap<>();
            for (Matcher m = ENTITY.matcher(declarations); m.find();) {
                final String value = m.group(2) != null ? m.group(2) : m.group(3) != null ? m.group(3) : "";
                final StringBuilder resolved = new StringBuilder();
                final Matcher c = CHARACTER.matcher(value);
                while (c.find()) c.appendReplacement(resolved, Matcher.quoteReplacement(character(c.group(1))));
                entities.putIfAbsent(m.group(1), c.appendTail(resolved).toString());
            }
        }
        defaults = new HashMap<>();
        for (Matcher m = ATTRIBUTES.matcher(declarations); m.find();) {
            for (Matcher a = ATTRIBUTE.matcher(m.group(2)); a.find();) {
                if (a.group(2) != null) defaults.computeIfAbsent(m.group(1), k -> new LinkedHashMap<>()).putIfAbsent(a.group(1), a.group(2));
            }
        }
    }

    // XmlPullParser -----------------------------------------------------------------

    @Override
    public int next() throws XmlPullParserException, IOException {
        return next(false);
    }

    @Override
    public int nextToken() throws XmlPullParserException, IOException {
        return next(true);
    }

    @Override
    public int nextTag() throws XmlPullParserException, IOException {
        next();
        if (type == TEXT && white) next();
        if (type != START_TAG && type != END_TAG) throw wrong("unexpected type");
        return type;
    }

    @Override
    public String nextText() throws XmlPullParserException, IOException {
        if (type != START_TAG) throw wrong("precondition: START_TAG");
        String result = "";
        if (next() == TEXT) {
            result = text;
            next();
        }
        if (type != END_TAG) throw wrong("END_TAG expected");
        return result;
    }

    @Override
    public void require(int wanted, String namespace, String name) throws XmlPullParserException, IOException {
        if (wanted != type || namespace != null && !namespace.equals(this.namespace) || name != null && !name.equals(this.name))
            throw wrong("expected: " + TYPES[wanted] + " {" + namespace + "}" + name);
    }

    @Override
    public void setInput(Reader in) throws XmlPullParserException {
        reader = in;
        encoding = null;
        declaration.clear();
        entities = null;
        defaults = null;
        external = started = rootSeen = empty = false;
        outer = null;
        type = START_DOCUMENT;
        at = end = line = column = depth = fromEntities = 0;
        declared.clear();
        text = name = prefix = namespace = mistake = null;
        attributeCount = -1;
    }

    @Override
    public void setInput(InputStream stream, String charset) throws XmlPullParserException {
        if (stream == null) throw new IllegalArgumentException("is == null");
        try {
            final ByteArrayOutputStream head = new ByteArrayOutputStream();
            final String found = charset != null ? charset : detect(stream, head);
            setInput(new InputStreamReader(new SequenceInputStream(new ByteArrayInputStream(head.toByteArray()), stream), found));
            encoding = found;
            if (ensure(1) && buffer[at] == '\ufeff') buffer[at] = ' ';
        } catch (IOException e) {
            throw new XmlPullParserException("Invalid stream or encoding: " + e, this, e);
        }
    }

    /** From the byte order mark, else how "<?" is written, else what the declaration says. Keeps what it read in `head`. */
    private static String detect(InputStream stream, ByteArrayOutputStream head) throws IOException {
        int first = 0;
        for (int b; head.size() < 4 && (b = stream.read()) >= 0; first = first << 8 | b) head.write(b);
        if (head.size() < 4) return "UTF-8";
        switch (first) {
            case 0x0000feff, 0x0000003c: return "UTF-32BE";
            case 0xfffe0000, 0x3c000000: return "UTF-32LE";
            case 0x003c003f: return "UTF-16BE";
            case 0x3c003f00: return "UTF-16LE";
            default:
        }
        if (first >>> 16 == 0xfeff) return "UTF-16BE";
        if (first >>> 16 == 0xfffe) return "UTF-16LE";
        if (first != 0x3c3f786d) return "UTF-8";
        for (int b = 0; b != '>' && (b = stream.read()) >= 0;) head.write(b);
        final Matcher m = Pattern.compile("encoding\\s*=\\s*[\"']([^\"']+)[\"']").matcher(head.toString("ISO-8859-1"));
        return m.find() ? m.group(1) : "UTF-8";
    }

    @Override
    public String getInputEncoding() {
        return encoding;
    }

    @Override
    public void setFeature(String feature, boolean state) throws XmlPullParserException {
        switch (feature) {
            case FEATURE_PROCESS_NAMESPACES -> namespaces = state;
            case FEATURE_PROCESS_DOCDECL -> doctype = state;
            case Xml.FEATURE_RELAXED -> relaxed = state;
            default -> throw wrong("unsupported feature: " + feature);
        }
    }

    @Override
    public boolean getFeature(String feature) {
        return switch (feature) {
            case FEATURE_PROCESS_NAMESPACES -> namespaces;
            case FEATURE_PROCESS_DOCDECL -> doctype;
            case Xml.FEATURE_RELAXED -> relaxed;
            default -> false;
        };
    }

    @Override
    public void setProperty(String property, Object value) throws XmlPullParserException {
        if (!property.equals("http://xmlpull.org/v1/doc/properties.html#location")) throw new XmlPullParserException("unsupported property: " + property);
        location = value;
    }

    @Override
    public Object getProperty(String property) {
        final String standalone = declaration.get("standalone");
        return switch (property) {
            case "http://xmlpull.org/v1/doc/properties.html#xmldecl-version" -> declaration.get("version");
            case "http://xmlpull.org/v1/doc/properties.html#xmldecl-standalone" -> standalone == null ? null : (Object) standalone.equals("yes");
            case "http://xmlpull.org/v1/doc/properties.html#location" -> location != null ? location : String.valueOf(reader);
            default -> null;
        };
    }

    @Override
    public void defineEntityReplacementText(String entity, String value) throws XmlPullParserException {
        if (doctype) throw new IllegalStateException("Entity replacement text may not be defined with DOCTYPE processing enabled.");
        if (reader == null) throw new IllegalStateException("Entity replacement text must be defined after setInput()");
        if (entities == null) entities = new HashMap<>();
        entities.put(entity, value);
    }

    @Override
    public int getNamespaceCount(int depth) throws XmlPullParserException {
        if (depth > this.depth) throw new IndexOutOfBoundsException();
        return declaredAt[depth];
    }

    @Override
    public String getNamespacePrefix(int pos) throws XmlPullParserException {
        return declared.get(pos * 2);
    }

    @Override
    public String getNamespaceUri(int pos) throws XmlPullParserException {
        return declared.get(pos * 2 + 1);
    }

    @Override
    public String getNamespace(String prefix) {
        if ("xml".equals(prefix)) return "http://www.w3.org/XML/1998/namespace";
        if ("xmlns".equals(prefix)) return "http://www.w3.org/2000/xmlns/";
        for (int i = declared.size() - 2; i >= 0; i -= 2) {
            if (prefix == null ? declared.get(i) == null : prefix.equals(declared.get(i))) return declared.get(i + 1);
        }
        return null;
    }

    @Override
    public int getDepth() {
        return depth;
    }

    @Override
    public String getPositionDescription() {
        final StringBuilder b = new StringBuilder(TYPES[Math.abs(type)]).append(' ');
        if (type == START_TAG || type == END_TAG) {
            if (empty) b.append("(empty) ");
            b.append(type == START_TAG ? "<" : "</");
            if (prefix != null) b.append('{').append(namespace).append('}').append(prefix).append(':');
            b.append(name);
            for (int i = 0; i < attributeCount * 4; i += 4) {
                b.append(' ');
                if (attributes[i + 1] != null) b.append('{').append(attributes[i]).append('}').append(attributes[i + 1]).append(':');
                b.append(attributes[i + 2]).append("='").append(attributes[i + 3]).append('\'');
            }
            b.append('>');
        } else if (type == TEXT && white) {
            b.append("(whitespace)");
        } else if (type >= TEXT && type != IGNORABLE_WHITESPACE && text != null) {
            b.append(text.length() > 16 ? text.substring(0, 16) + "..." : text);
        }
        b.append('@').append(getLineNumber()).append(':').append(getColumnNumber());
        if (location != null || reader != null) b.append(" in ").append(location != null ? location : reader);
        return b.toString();
    }

    @Override
    public int getLineNumber() {
        return position()[0] + 1;
    }

    @Override
    public int getColumnNumber() {
        return position()[1] + 1;
    }

    @Override
    public boolean isWhitespace() throws XmlPullParserException {
        if (type != TEXT && type != IGNORABLE_WHITESPACE && type != CDSECT) throw wrong("Wrong event type");
        return white;
    }

    @Override
    public String getText() {
        return text;
    }

    @Override
    public char[] getTextCharacters(int[] holderForStartAndLength) {
        holderForStartAndLength[0] = text == null ? -1 : 0;
        holderForStartAndLength[1] = text == null ? -1 : text.length();
        return text == null ? null : text.toCharArray();
    }

    @Override
    public String getNamespace() {
        return namespace;
    }

    @Override
    public String getName() {
        return name;
    }

    @Override
    public String getPrefix() {
        return prefix;
    }

    @Override
    public boolean isEmptyElementTag() throws XmlPullParserException {
        if (type != START_TAG) throw wrong("Wrong event type");
        return empty;
    }

    @Override
    public int getAttributeCount() {
        return attributeCount;
    }

    private String attribute(int index, int field) {
        if (index < 0 || index >= attributeCount) throw new IndexOutOfBoundsException(String.valueOf(index));
        return attributes[index * 4 + field];
    }

    @Override
    public String getAttributeNamespace(int index) {
        return attribute(index, 0);
    }

    @Override
    public String getAttributePrefix(int index) {
        return attribute(index, 1);
    }

    @Override
    public String getAttributeName(int index) {
        return attribute(index, 2);
    }

    @Override
    public String getAttributeValue(int index) {
        return attribute(index, 3);
    }

    @Override
    public String getAttributeType(int index) {
        return "CDATA";
    }

    @Override
    public boolean isAttributeDefault(int index) {
        return false;
    }

    @Override
    public String getAttributeValue(String namespace, String name) {
        for (int i = attributeCount * 4 - 4; i >= 0; i -= 4) {
            if (attributes[i + 2].equals(name) && (namespace == null || attributes[i].equals(namespace))) return attributes[i + 3];
        }
        return null;
    }

    @Override
    public int getEventType() throws XmlPullParserException {
        return type;
    }
}
