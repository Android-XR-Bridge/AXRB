/*
 * Written for this project, with the serializer of kXML 2, which Android uses, as
 * the measure: the output, most error texts and a few lines are the same. Its notice:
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

import java.io.IOException;
import java.io.OutputStream;
import java.io.OutputStreamWriter;
import java.io.Writer;
import java.nio.charset.StandardCharsets;
import java.util.ArrayList;
import java.util.List;
import java.util.Locale;
import java.util.Objects;
import org.xmlpull.v1.XmlSerializer;

/** The serializer behind Xml.newSerializer(). Writes the same text as Android's, down to the spaces: applications compare it. */
public final class XmlTextSerializer implements XmlSerializer {
    private static final String INDENT = "http://xmlpull.org/v1/doc/features.html#indent-output";
    private static final int FLUSH = 8192;

    /** `declared`: how many namespaces were known before this element's; `indented`: whether its parent's children are. */
    private record Element(String namespace, String prefix, String name, int declared, boolean indented) {}

    private Writer writer;
    private String encoding;
    private boolean unicode;  // else characters above 126 are written as numbers
    private final StringBuilder out = new StringBuilder();
    private final List<Element> open = new ArrayList<>();
    private boolean inTag;  // the last of `open` can still get attributes
    private final List<String> namespaces = new ArrayList<>();  // prefix, address; those behind `declared` belong to the next element
    private int declared;
    private int generated;
    private boolean indent;

    private void write(String s) throws IOException {
        out.append(s);
        if (out.length() >= FLUSH) flushText();
    }

    private void flushText() throws IOException {
        if (out.length() == 0) return;
        writer.append(out);
        writer.flush();
        out.setLength(0);
    }

    private Element last() {
        return open.get(open.size() - 1);
    }

    /** Ends the start tag, if one is open. */
    private void closeTag(boolean empty) throws IOException {
        if (!inTag) return;
        for (int i = declared; i < namespaces.size() / 2; i++) {
            final String prefix = namespaces.get(i * 2), address = namespaces.get(i * 2 + 1);
            if (prefix.isEmpty()) checkDefault(last().namespace, address);
            write(prefix.isEmpty() ? " xmlns=\"" : " xmlns:" + prefix + "=\"");
            escape(address, '"');
            write("\"");
        }
        declared = namespaces.size() / 2;
        inTag = false;
        write(empty ? " />" : ">");
    }

    private static void checkDefault(String namespace, String address) {
        if ("".equals(namespace) && !address.isEmpty()) throw new IllegalStateException("Cannot set default namespace for elements in no namespace");
    }

    private static boolean allowed(char c) {
        return c >= ' ' && c <= 0xd7ff || c >= 0xe000 && c <= 0xfffd || c == '\t' || c == '\n' || c == '\r';
    }

    /** The number of the character that s[i] and s[i + 1] make; all others that XML does not allow are an error. */
    private static String pair(String s, int i) {
        final char high = s.charAt(i);
        if (!Character.isHighSurrogate(high) || i + 1 == s.length()) throw new IllegalArgumentException("Illegal character (U+" + Integer.toHexString(high) + ")");
        final char low = s.charAt(i + 1);
        if (!Character.isLowSurrogate(low))
            throw new IllegalArgumentException("Bad surrogate pair (U+" + Integer.toHexString(high) + " U+" + Integer.toHexString(low) + ")");
        return "&#" + Character.toCodePoint(high, low) + ";";
    }

    /** `quote`: the attribute's, or 0 for text. */
    private void escape(String s, char quote) throws IOException {
        for (int i = 0; i < s.length(); i++) {
            final char c = s.charAt(i);
            if (c == '&') out.append("&amp;");
            else if (c == '<') out.append("&lt;");
            else if (c == '>') out.append("&gt;");
            else if (c == quote) out.append(c == '"' ? "&quot;" : "&apos;");
            else if (!allowed(c)) out.append(pair(s, i++));
            else if (c < ' ' ? quote != 0 : c >= 127 && !unicode) out.append("&#").append((int) c).append(';');
            else out.append(c);
            if (out.length() >= FLUSH) flushText();
        }
    }

    private void newLine() throws IOException {
        write("\r\n" + "  ".repeat(open.size()));
    }

    // XmlSerializer -----------------------------------------------------------------

    @Override
    public void setOutput(OutputStream os, String encoding) throws IOException {
        if (os == null) throw new IllegalArgumentException("os == null");
        setOutput(encoding == null ? new OutputStreamWriter(os, StandardCharsets.UTF_8) : new OutputStreamWriter(os, encoding));
        setEncoding(encoding);
    }

    private void setEncoding(String encoding) {
        this.encoding = encoding;
        unicode |= encoding != null && encoding.toLowerCase(Locale.US).startsWith("utf");
    }

    @Override
    public void setOutput(Writer writer) {
        this.writer = writer;
        unicode = inTag = false;
        open.clear();
        generated = 0;
        namespaces.clear();
        namespaces.addAll(List.of("", "", "xml", "http://www.w3.org/XML/1998/namespace"));
        declared = 2;
    }

    @Override
    public void startDocument(String encoding, Boolean standalone) throws IOException {
        if (encoding != null) setEncoding(encoding);
        write("<?xml version='1.0' " + (this.encoding == null ? "" : "encoding='" + this.encoding + "' ")
                + (standalone == null ? "" : "standalone='" + (standalone ? "yes" : "no") + "' ") + "?>");
    }

    @Override
    public void endDocument() throws IOException {
        while (!open.isEmpty()) endTag(last().namespace, last().name);
        flush();
    }

    @Override
    public void setPrefix(String prefix, String namespace) throws IOException {
        closeTag(false);
        declare(prefix == null ? "" : prefix, namespace == null ? "" : namespace);
    }

    private void declare(String prefix, String address) {
        if (prefix.equals(findPrefix(address, true))) return;
        namespaces.add(prefix);
        namespaces.add(address);
    }

    private String findPrefix(String address, boolean orDefault) {
        for (int i = namespaces.size() - 2; i >= 0; i -= 2) {
            final String prefix = namespaces.get(i);
            if (!namespaces.get(i + 1).equals(address) || prefix.isEmpty() && !orDefault) continue;
            boolean hidden = false;  // by a later namespace with the same prefix
            for (int j = i + 2; j < namespaces.size() && !hidden; j += 2) hidden = namespaces.get(j).equals(prefix);
            if (!hidden) return prefix;
        }
        return null;
    }

    private String prefixOf(String address, boolean orDefault) {
        String prefix = findPrefix(address, orDefault);
        if (prefix != null) return prefix;
        prefix = "";
        if (!address.isEmpty()) {
            boolean taken;
            do {
                prefix = "n" + generated++;
                taken = false;
                for (int i = 0; i < namespaces.size() && !taken; i += 2) taken = namespaces.get(i).equals(prefix);
            } while (taken);
        }
        declare(prefix, address);
        return prefix;
    }

    @Override
    public String getPrefix(String namespace, boolean generatePrefix) {
        return generatePrefix ? prefixOf(namespace, false) : findPrefix(namespace, false);
    }

    @Override
    public XmlSerializer startTag(String namespace, String name) throws IOException {
        closeTag(false);
        if (indent) newLine();
        final String prefix = namespace == null ? "" : prefixOf(namespace, true);
        for (int i = declared; i < namespaces.size() / 2; i++) if (namespaces.get(i * 2).isEmpty()) checkDefault(namespace, namespaces.get(i * 2 + 1));
        write(prefix.isEmpty() ? "<" + name : "<" + prefix + ":" + name);
        open.add(new Element(namespace, prefix, name, declared, indent));
        inTag = true;
        return this;
    }

    @Override
    public XmlSerializer attribute(String namespace, String name, String value) throws IOException {
        if (!inTag) throw new IllegalStateException("illegal position for attribute");
        final String prefix = namespace == null || namespace.isEmpty() ? "" : prefixOf(namespace, false);
        final char quote = value.indexOf('"') < 0 ? '"' : '\'';
        write(" " + (prefix.isEmpty() ? "" : prefix + ":") + name + "=" + quote);
        escape(value, quote);
        write(String.valueOf(quote));
        return this;
    }

    @Override
    public XmlSerializer endTag(String namespace, String name) throws IOException {
        if (open.isEmpty() || !Objects.equals(namespace, last().namespace) || !name.equals(last().name))
            throw new IllegalArgumentException("</{" + namespace + "}" + name + "> does not match start");
        final Element element = last();
        final boolean empty = inTag;
        closeTag(true);
        open.remove(open.size() - 1);
        if (!empty) {
            if (indent) newLine();
            write(element.prefix.isEmpty() ? "</" + name + ">" : "</" + element.prefix + ":" + name + ">");
        }
        indent = element.indented;
        declared = element.declared;
        namespaces.subList(declared * 2, namespaces.size()).clear();
        return this;
    }

    @Override
    public XmlSerializer text(String text) throws IOException {
        closeTag(false);
        indent = false;  // spaces would change what is there
        escape(text, (char) 0);
        return this;
    }

    @Override
    public XmlSerializer text(char[] buf, int start, int len) throws IOException {
        return text(new String(buf, start, len));
    }

    @Override
    public void ignorableWhitespace(String text) throws IOException {
        text(text);
    }

    @Override
    public void cdsect(String text) throws IOException {
        closeTag(false);
        final StringBuilder b = new StringBuilder("<![CDATA[");
        for (int i = 0; i < text.length(); i++) {
            // What a section cannot hold is between two of them.
            if (text.startsWith("]]>", i)) {
                b.append("]]]]><![CDATA[>");
                i += 2;
            } else if (allowed(text.charAt(i))) {
                b.append(text.charAt(i));
            } else {
                b.append("]]>").append(pair(text, i++)).append("<![CDATA[");
            }
        }
        write(b.append("]]>").toString());
    }

    @Override
    public void entityRef(String text) throws IOException {
        closeTag(false);
        write("&" + text + ";");
    }

    @Override
    public void processingInstruction(String text) throws IOException {
        closeTag(false);
        write("<?" + text + "?>");
    }

    @Override
    public void comment(String text) throws IOException {
        closeTag(false);
        write("<!--" + text + "-->");
    }

    @Override
    public void docdecl(String text) throws IOException {
        write("<!DOCTYPE" + text + ">");
    }

    @Override
    public void flush() throws IOException {
        closeTag(false);
        flushText();
    }

    @Override
    public int getDepth() {
        return open.size();
    }

    @Override
    public String getNamespace() {
        return open.isEmpty() ? null : last().namespace;
    }

    @Override
    public String getName() {
        return open.isEmpty() ? null : last().name;
    }

    @Override
    public void setFeature(String name, boolean state) {
        if (!name.equals(INDENT)) throw new RuntimeException("Unsupported Feature");
        indent = state;
        if (inTag) open.set(open.size() - 1, new Element(last().namespace, last().prefix, last().name, last().declared, state));
    }

    @Override
    public boolean getFeature(String name) {
        return name.equals(INDENT) && indent;
    }

    @Override
    public void setProperty(String name, Object value) {
        throw new RuntimeException("Unsupported Property:" + value);
    }

    @Override
    public Object getProperty(String name) {
        throw new RuntimeException("Unsupported property");
    }
}
