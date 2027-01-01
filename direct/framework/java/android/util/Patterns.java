package android.util;

import java.util.regex.Matcher;
import java.util.regex.Pattern;

/** Commonly used regular expressions (URLs, hosts, IP addresses, e-mail addresses, phone numbers). */
public class Patterns {
    private static final String OCTET = "(?:25[0-5]|2[0-4][0-9]|1[0-9]{2}|[1-9]?[0-9])";
    private static final String IPV4 = OCTET + "(?:\\." + OCTET + "){3}";

    // Letters and digits of any script; hyphens only inside a label.
    private static final String LABEL_CHAR = "[\\p{L}\\p{N}]";
    private static final String LABEL = LABEL_CHAR + "(?:[\\p{L}\\p{N}\\-]{0,61}" + LABEL_CHAR + ")?";
    private static final String TLD = "(?:[\\p{L}]{2,63}|xn--[a-zA-Z0-9\\-]{1,59})";
    private static final String HOST_NAME = "(?:" + LABEL + "\\.)+" + TLD;

    @Deprecated
    public static final String TOP_LEVEL_DOMAIN_STR = TLD;
    @Deprecated
    public static final Pattern TOP_LEVEL_DOMAIN = Pattern.compile(TLD);
    @Deprecated
    public static final String TOP_LEVEL_DOMAIN_STR_FOR_WEB_URL = TLD;

    public static final Pattern IP_ADDRESS = Pattern.compile(IPV4);

    public static final Pattern DOMAIN_NAME = Pattern.compile("(?:" + HOST_NAME + "|" + IPV4 + ")");

    private static final String USER_INFO = "(?:[a-zA-Z0-9$\\-_.+!*'(),;?&=]|%[0-9a-fA-F]{2}){1,64}"
            + "(?::(?:[a-zA-Z0-9$\\-_.+!*'(),;?&=]|%[0-9a-fA-F]{2}){1,25})?@";
    private static final String PATH_AND_QUERY = "[/?#][^\\s]*";

    public static final Pattern WEB_URL = Pattern.compile(
            "(?:(?:(?i:https?|rtsp|ftp)://)(?:" + USER_INFO + ")?)?"
                    + "(?:" + HOST_NAME + "|" + IPV4 + ")"
                    + "(?::[0-9]{1,5})?"
                    + "(?:" + PATH_AND_QUERY + ")?"
                    + "(?![\\p{L}\\p{N}])");

    private static final String ASCII_LABEL = "[A-Za-z0-9](?:[A-Za-z0-9\\-]{0,61}[A-Za-z0-9])?";

    public static final Pattern EMAIL_ADDRESS = Pattern.compile(
            "[A-Za-z0-9._%+\\-]{1,256}@(?:" + ASCII_LABEL + "\\.)+[A-Za-z]{2,63}");

    /** Loose match for phone numbers such as "+1 (555) 123-4567". */
    public static final Pattern PHONE = Pattern.compile(
            "(?:\\+[0-9]+[\\- .]*)?(?:\\([0-9]+\\)[\\- .]*)?(?:[0-9][0-9\\- .]+[0-9])");

    private Patterns() {}

    /** Concatenates all non-null groups of the last match. */
    public static final String concatGroups(Matcher matcher) {
        StringBuilder b = new StringBuilder();
        for (int i = 1; i <= matcher.groupCount(); i++) {
            String s = matcher.group(i);
            if (s != null) b.append(s);
        }
        return b.toString();
    }

    /** The digits and plus signs of the whole last match. */
    public static final String digitsAndPlusOnly(Matcher matcher) {
        StringBuilder b = new StringBuilder();
        String s = matcher.group();
        for (int i = 0; i < s.length(); i++) {
            char c = s.charAt(i);
            if (c == '+' || Character.isDigit(c)) b.append(c);
        }
        return b.toString();
    }
}
