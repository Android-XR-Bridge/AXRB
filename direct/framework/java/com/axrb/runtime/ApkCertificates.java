package com.axrb.runtime;

import android.content.pm.Signature;
import android.util.Log;
import java.io.IOException;
import java.io.InputStream;
import java.io.RandomAccessFile;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.security.cert.Certificate;
import java.security.cert.CertificateFactory;
import java.util.ArrayList;
import java.util.Collection;
import java.util.Enumeration;
import java.util.zip.ZipEntry;
import java.util.zip.ZipFile;

/**
 * The certificates an APK names as its signers: from the APK Signing Block
 * (https://source.android.com/docs/security/features/apksigning/v2 and v3), or
 * from META-INF of an APK with only a JAR signature. Nothing is verified.
 */
public final class ApkCertificates {
    private static final int V2 = 0x7109871a;
    private static final int V3 = 0xf05368c0;
    private static final int V31 = 0x1b93ad61;

    private static String sPath;
    private static Signature[] sSigners;

    private ApkCertificates() {}

    public static synchronized Signature[] of(String apk) {
        if (!apk.equals(sPath)) {
            Signature[] signers = null;
            try {
                signers = fromSigningBlock(apk);
                if (signers == null) signers = fromJar(apk);
            } catch (Exception e) {
                Log.w("ApkCertificates", "cannot read the certificates of " + apk, e);
            }
            sSigners = signers != null ? signers : new Signature[0];
            sPath = apk;
        }
        return sSigners.clone();
    }

    private static ByteBuffer read(RandomAccessFile file, long at, long size) throws IOException {
        if (at < 0 || size < 0 || size > 1 << 26 || at + size > file.length()) throw new IOException("not an APK");
        final byte[] bytes = new byte[(int) size];
        file.seek(at);
        file.readFully(bytes);
        return ByteBuffer.wrap(bytes).order(ByteOrder.LITTLE_ENDIAN);
    }

    /** The next part of `b`, which its length precedes. */
    private static ByteBuffer part(ByteBuffer b) {
        final int size = b.getInt();
        final ByteBuffer out = b.slice().order(ByteOrder.LITTLE_ENDIAN);
        out.limit(size);
        b.position(b.position() + size);
        return out;
    }

    private static Signature[] fromSigningBlock(String apk) throws IOException {
        try (RandomAccessFile file = new RandomAccessFile(apk, "r")) {
            final long tail = Math.min(file.length(), 22 + 0xffff);
            final ByteBuffer end = read(file, file.length() - tail, tail);
            int record = (int) tail - 22;
            while (record >= 0 && end.getInt(record) != 0x06054b50) record--;
            if (record < 0) throw new IOException("not an APK");
            final long directory = end.getInt(record + 16) & 0xffffffffL;
            if (directory < 32) return null;
            final ByteBuffer footer = read(file, directory - 24, 24);
            if (footer.getLong(8) != 0x20676953204b5041L || footer.getLong(16) != 0x3234206b636f6c42L) return null;  // "APK Sig Block 42"
            final long size = footer.getLong(0);
            final ByteBuffer pairs = read(file, directory - size, size - 24);
            ByteBuffer best = null;
            int bestRank = 0;
            while (pairs.remaining() >= 12) {
                final long length = pairs.getLong();
                final int id = pairs.getInt();
                final int rank = id == V31 ? 3 : id == V3 ? 2 : id == V2 ? 1 : 0;
                if (rank > bestRank) {
                    bestRank = rank;
                    best = pairs.slice().order(ByteOrder.LITTLE_ENDIAN);
                }
                pairs.position(pairs.position() + (int) length - 4);
            }
            if (best == null) return null;
            final ArrayList<Signature> signers = new ArrayList<>();
            for (ByteBuffer all = part(best); all.hasRemaining();) {
                final ByteBuffer data = part(part(all));
                part(data);  // the digests
                final ByteBuffer first = part(part(data));
                final byte[] certificate = new byte[first.remaining()];
                first.get(certificate);
                signers.add(new Signature(certificate));
            }
            return signers.toArray(new Signature[0]);
        }
    }

    private static Signature[] fromJar(String apk) throws Exception {
        final ArrayList<Signature> signers = new ArrayList<>();
        try (ZipFile zip = new ZipFile(apk)) {
            for (Enumeration<? extends ZipEntry> e = zip.entries(); e.hasMoreElements();) {
                final ZipEntry entry = e.nextElement();
                if (!entry.getName().matches("META-INF/[^/]+\\.(RSA|DSA|EC)")) continue;
                try (InputStream in = zip.getInputStream(entry)) {
                    final Collection<? extends Certificate> chain = CertificateFactory.getInstance("X.509").generateCertificates(in);
                    if (!chain.isEmpty()) signers.add(new Signature(chain.iterator().next().getEncoded()));
                }
            }
        }
        return signers.toArray(new Signature[0]);
    }
}
