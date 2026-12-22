// time.h, sys/time.h: clocks through the system-call layer, calendar
// conversion in the host's local time zone.

#include "libc.h"

#include "../platform/os.h"

#include <ctime>

namespace axrb::hle::libc {
using namespace linux_abi;

namespace {

// bionic's struct tm (LP64).
struct GuestTm {
    int32_t sec, min, hour, mday, mon, year, wday, yday, isdst;
    int32_t pad;
    int64_t gmtoff;
    uint64_t zone;
};
static_assert(sizeof(GuestTm) == 56);

uint64_t g_tzname = 0;  // char* tzname[2]
uint64_t g_timezone = 0, g_daylight = 0;
uint64_t g_zone_names[2] = {};

int64_t time_(int64_t* out) {
    int64_t ts[2];
    sys_raw(113, CLOCK_REALTIME_, reinterpret_cast<u64>(ts));
    if (out) *out = ts[0];
    return ts[0];
}
int clock_gettime_(int clock, u64 ts) { return static_cast<int>(sys(113, static_cast<u64>(clock), ts)); }
int clock_getres_(int clock, u64 ts) { return static_cast<int>(sys(114, static_cast<u64>(clock), ts)); }
int clock_settime_(int, u64) {
    set_errno(EPERM_);
    return -1;
}
int clock_nanosleep_(int clock, int flags, u64 req, u64 rem) {
    const i64 r = sys_raw(115, static_cast<u64>(clock), static_cast<u64>(flags), req, rem);
    return r < 0 ? static_cast<int>(-r) : 0;
}
int clock_getcpuclockid_(int, int* clock) {
    *clock = CLOCK_PROCESS_CPUTIME_ID_;
    return 0;
}
int gettimeofday_(u64 tv, u64 tz) { return static_cast<int>(sys(169, tv, tz)); }
int settimeofday_(u64, u64) {
    set_errno(EPERM_);
    return -1;
}
int nanosleep_(u64 req, u64 rem) { return static_cast<int>(sys(101, req, rem)); }
unsigned sleep_(unsigned seconds) {
    int64_t req[2] = {seconds, 0}, rem[2] = {};
    if (sys(101, reinterpret_cast<u64>(req), reinterpret_cast<u64>(rem)) < 0) return static_cast<unsigned>(rem[0]);
    return 0;
}
int usleep_(uint64_t micros) {
    int64_t req[2] = {static_cast<int64_t>(micros / 1000000), static_cast<int64_t>((micros % 1000000) * 1000)};
    return static_cast<int>(sys(101, reinterpret_cast<u64>(req), 0));
}
int64_t clock_() {
    int64_t ts[2];
    sys_raw(113, CLOCK_PROCESS_CPUTIME_ID_, reinterpret_cast<u64>(ts));
    return ts[0] * 1000000 + ts[1] / 1000;  // CLOCKS_PER_SEC = 1000000
}
int64_t times_(u64 buf) { return sys(153, buf); }
double difftime_(int64_t a, int64_t b) { return static_cast<double>(a - b); }

// Days from civil (proleptic Gregorian), Howard Hinnant's algorithm.
int64_t days_from_civil(int64_t y, unsigned m, unsigned d) {
    y -= m <= 2;
    const int64_t era = (y >= 0 ? y : y - 399) / 400;
    const unsigned yoe = static_cast<unsigned>(y - era * 400);
    const unsigned doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    const unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + static_cast<int64_t>(doe) - 719468;
}
bool leap(int64_t y) { return (y % 4 == 0 && y % 100 != 0) || y % 400 == 0; }

void fill_tm(int64_t t, int64_t offset, int isdst, uint64_t zone, GuestTm* out) {
    int64_t local = t + offset;
    int64_t days = local / 86400, rem = local % 86400;
    if (rem < 0) {
        rem += 86400;
        --days;
    }
    out->hour = static_cast<int32_t>(rem / 3600);
    out->min = static_cast<int32_t>(rem % 3600 / 60);
    out->sec = static_cast<int32_t>(rem % 60);
    out->wday = static_cast<int32_t>((days % 7 + 11) % 7);  // 1970-01-01 was a Thursday
    // civil_from_days
    const int64_t z = days + 719468;
    const int64_t era = (z >= 0 ? z : z - 146096) / 146097;
    const unsigned doe = static_cast<unsigned>(z - era * 146097);
    const unsigned yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    int64_t y = static_cast<int64_t>(yoe) + era * 400;
    const unsigned doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    const unsigned mp = (5 * doy + 2) / 153;
    const unsigned d = doy - (153 * mp + 2) / 5 + 1;
    const unsigned m = mp < 10 ? mp + 3 : mp - 9;
    y += m <= 2;
    out->year = static_cast<int32_t>(y - 1900);
    out->mon = static_cast<int32_t>(m - 1);
    out->mday = static_cast<int32_t>(d);
    out->yday = static_cast<int32_t>(days - days_from_civil(y, 1, 1));
    out->isdst = isdst;
    out->gmtoff = offset;
    out->zone = zone;
}

// The host's UTC offset at `t` (seconds east) and whether DST applies.
int64_t local_offset(int64_t t, int& isdst) {
    std::tm host{};
    const time_t when = static_cast<time_t>(t);
#ifdef _WIN32
    if (localtime_s(&host, &when) != 0) {
        isdst = 0;
        return 0;
    }
    isdst = host.tm_isdst > 0;
    std::tm utc{};
    gmtime_s(&utc, &when);
    const int64_t local_days = days_from_civil(host.tm_year + 1900, static_cast<unsigned>(host.tm_mon + 1), static_cast<unsigned>(host.tm_mday));
    const int64_t utc_days = days_from_civil(utc.tm_year + 1900, static_cast<unsigned>(utc.tm_mon + 1), static_cast<unsigned>(utc.tm_mday));
    return (local_days - utc_days) * 86400 + (host.tm_hour - utc.tm_hour) * 3600 + (host.tm_min - utc.tm_min) * 60 +
           (host.tm_sec - utc.tm_sec);
#else
    isdst = 0;
    if (!localtime_r(&when, &host)) return 0;
    isdst = host.tm_isdst > 0;
    return host.tm_gmtoff;
#endif
}

GuestTm* gmtime_r_(const int64_t* t, GuestTm* out) {
    static uint64_t utc = [] {
        uint64_t at = guest_static(8, 8);
        std::memcpy(reinterpret_cast<void*>(at), "UTC", 4);
        return at;
    }();
    fill_tm(*t, 0, 0, utc, out);
    return out;
}
GuestTm* localtime_r_(const int64_t* t, GuestTm* out) {
    int isdst;
    const int64_t offset = local_offset(*t, isdst);
    fill_tm(*t, offset, isdst, g_zone_names[isdst ? 1 : 0], out);
    return out;
}
GuestTm* gmtime_(const int64_t* t) {
    thread_local GuestTm* tm = nullptr;
    if (!tm) tm = static_cast<GuestTm*>(gcalloc(1, sizeof(GuestTm)));
    return gmtime_r_(t, tm);
}
GuestTm* localtime_(const int64_t* t) {
    thread_local GuestTm* tm = nullptr;
    if (!tm) tm = static_cast<GuestTm*>(gcalloc(1, sizeof(GuestTm)));
    return localtime_r_(t, tm);
}
int64_t timegm_(GuestTm* tm) {
    int64_t y = tm->year + 1900;
    int64_t mon = tm->mon;
    y += mon / 12;
    mon %= 12;
    if (mon < 0) {
        mon += 12;
        --y;
    }
    const int64_t days = days_from_civil(y, static_cast<unsigned>(mon + 1), 1) + tm->mday - 1;
    const int64_t t = days * 86400 + tm->hour * 3600ll + tm->min * 60ll + tm->sec;
    fill_tm(t, 0, 0, tm->zone, tm);
    return t;
}
int64_t mktime_(GuestTm* tm) {
    GuestTm copy = *tm;
    int64_t t = timegm_(&copy);
    int isdst;
    int64_t offset = local_offset(t, isdst);
    t -= offset;
    offset = local_offset(t, isdst);  // the offset at the actual instant
    t = timegm_(&copy) - offset;
    localtime_r_(&t, tm);
    return t;
}
void tzset_() {}

const char* const kDays[] = {"Sunday", "Monday", "Tuesday", "Wednesday", "Thursday", "Friday", "Saturday"};
const char* const kMonths[] = {"January", "February", "March", "April", "May", "June", "July", "August", "September",
                               "October", "November", "December"};

std::string format_time(const char* fmt, const GuestTm* tm) {
    std::string out;
    char b[64];
    auto num = [&](int width, int64_t v, char pad = '0') {
        std::snprintf(b, sizeof b, pad == '0' ? "%0*lld" : "%*lld", width, static_cast<long long>(v));
        out += b;
    };
    const int64_t year = tm->year + 1900LL;
    for (const char* p = fmt; *p; ++p) {
        if (*p != '%') {
            out += *p;
            continue;
        }
        ++p;
        while (*p == 'E' || *p == 'O' || *p == '-' || *p == '_' || *p == '0' || *p == '^' || *p == '#') ++p;
        switch (*p) {
            case 'a': out.append(kDays[tm->wday % 7], 3); break;
            case 'A': out += kDays[tm->wday % 7]; break;
            case 'b': case 'h': out.append(kMonths[tm->mon % 12], 3); break;
            case 'B': out += kMonths[tm->mon % 12]; break;
            case 'c': out += format_time("%a %b %e %H:%M:%S %Y", tm); break;
            case 'C': num(2, year / 100); break;
            case 'd': num(2, tm->mday); break;
            case 'D': out += format_time("%m/%d/%y", tm); break;
            case 'e': num(2, tm->mday, ' '); break;
            case 'F': out += format_time("%Y-%m-%d", tm); break;
            case 'H': num(2, tm->hour); break;
            case 'I': num(2, tm->hour % 12 ? tm->hour % 12 : 12); break;
            case 'j': num(3, tm->yday + 1); break;
            case 'k': num(2, tm->hour, ' '); break;
            case 'l': num(2, tm->hour % 12 ? tm->hour % 12 : 12, ' '); break;
            case 'm': num(2, tm->mon + 1); break;
            case 'M': num(2, tm->min); break;
            case 'n': out += '\n'; break;
            case 'p': out += tm->hour < 12 ? "AM" : "PM"; break;
            case 'P': out += tm->hour < 12 ? "am" : "pm"; break;
            case 'r': out += format_time("%I:%M:%S %p", tm); break;
            case 'R': out += format_time("%H:%M", tm); break;
            case 's': {
                GuestTm copy = *tm;
                num(1, mktime_(&copy));
                break;
            }
            case 'S': num(2, tm->sec); break;
            case 't': out += '\t'; break;
            case 'T': out += format_time("%H:%M:%S", tm); break;
            case 'u': num(1, tm->wday ? tm->wday : 7); break;
            case 'U': num(2, (tm->yday + 7 - tm->wday) / 7); break;
            case 'w': num(1, tm->wday); break;
            case 'W': num(2, (tm->yday + 7 - (tm->wday + 6) % 7) / 7); break;
            case 'V': case 'G': case 'g': {
                // ISO 8601 week-based year and week.
                int wday = (tm->wday + 6) % 7;  // Monday = 0
                int64_t y = year;
                int week = (tm->yday - wday + 10) / 7;
                if (week < 1) {
                    --y;
                    const int days = leap(y) ? 366 : 365;
                    week = (tm->yday + days - wday + 10) / 7;
                } else if (week == 53 && (tm->yday - wday + 10 - (leap(y) ? 366 : 365)) / 7 >= 1) {
                    week = 1;
                    ++y;
                }
                if (*p == 'V') num(2, week);
                else if (*p == 'G') num(4, y);
                else num(2, y % 100);
                break;
            }
            case 'x': out += format_time("%m/%d/%y", tm); break;
            case 'X': out += format_time("%H:%M:%S", tm); break;
            case 'y': num(2, year % 100); break;
            case 'Y': num(1, year); break;
            case 'z': {
                const int64_t off = tm->gmtoff;
                std::snprintf(b, sizeof b, "%c%02lld%02lld", off < 0 ? '-' : '+', static_cast<long long>((off < 0 ? -off : off) / 3600),
                              static_cast<long long>((off < 0 ? -off : off) % 3600 / 60));
                out += b;
                break;
            }
            case 'Z': out += tm->zone ? reinterpret_cast<const char*>(tm->zone) : "UTC"; break;
            case '%': out += '%'; break;
            case 0: return out;
            default: out += '%'; out += *p; break;
        }
    }
    return out;
}

size_t strftime_(char* out, size_t max, const char* fmt, const GuestTm* tm) {
    const std::string text = format_time(fmt, tm);
    if (text.size() + 1 > max) return 0;
    std::memcpy(out, text.c_str(), text.size() + 1);
    return text.size();
}
size_t strftime_l_(char* out, size_t max, const char* fmt, const GuestTm* tm, u64) { return strftime_(out, max, fmt, tm); }

char* strptime_(const char* s, const char* fmt, GuestTm* tm) {
    auto number = [&](int max_digits, int& out) {
        while (*s == ' ') ++s;
        int n = 0, digits = 0;
        bool negative = false;
        if (*s == '-' || *s == '+') negative = *s++ == '-';
        while (digits < max_digits && *s >= '0' && *s <= '9') {
            n = n * 10 + (*s++ - '0');
            ++digits;
        }
        out = negative ? -n : n;
        return digits > 0;
    };
    auto name = [&](const char* const* names, int count, int& out) {
        for (int i = 0; i < count; ++i) {
            const size_t full = std::strlen(names[i]);
            if (compare_no_case(s, names[i], full) == 0) {
                s += full;
                out = i;
                return true;
            }
            if (compare_no_case(s, names[i], 3) == 0) {
                s += 3;
                out = i;
                return true;
            }
        }
        return false;
    };
    for (const char* p = fmt; *p; ++p) {
        if (std::isspace(static_cast<unsigned char>(*p))) {
            while (std::isspace(static_cast<unsigned char>(*s))) ++s;
            continue;
        }
        if (*p != '%') {
            if (*s++ != *p) return nullptr;
            continue;
        }
        ++p;
        int v;
        switch (*p) {
            case 'Y': if (!number(4, v)) return nullptr; tm->year = v - 1900; break;
            case 'y': if (!number(2, v)) return nullptr; tm->year = v < 69 ? v + 100 : v; break;
            case 'm': if (!number(2, v)) return nullptr; tm->mon = v - 1; break;
            case 'd': case 'e': if (!number(2, v)) return nullptr; tm->mday = v; break;
            case 'H': case 'k': if (!number(2, v)) return nullptr; tm->hour = v; break;
            case 'I': case 'l': if (!number(2, v)) return nullptr; tm->hour = v % 12; break;
            case 'M': if (!number(2, v)) return nullptr; tm->min = v; break;
            case 'S': if (!number(2, v)) return nullptr; tm->sec = v; break;
            case 'j': if (!number(3, v)) return nullptr; tm->yday = v - 1; break;
            case 'b': case 'B': case 'h': if (!name(kMonths, 12, v)) return nullptr; tm->mon = v; break;
            case 'a': case 'A': if (!name(kDays, 7, v)) return nullptr; tm->wday = v; break;
            case 'p':
                if (compare_no_case(s, "PM", 2) == 0) tm->hour = tm->hour % 12 + 12;
                else if (compare_no_case(s, "AM", 2) != 0) return nullptr;
                s += 2;
                break;
            case 'T': if (!(s = strptime_(s, "%H:%M:%S", tm))) return nullptr; break;
            case 'D': if (!(s = strptime_(s, "%m/%d/%y", tm))) return nullptr; break;
            case 'F': if (!(s = strptime_(s, "%Y-%m-%d", tm))) return nullptr; break;
            case 'R': if (!(s = strptime_(s, "%H:%M", tm))) return nullptr; break;
            case 'z': {
                if (*s == 'Z') {
                    ++s;
                    tm->gmtoff = 0;
                    break;
                }
                const int sign = *s == '-' ? -1 : 1;
                if (*s == '+' || *s == '-') ++s;
                int h = 0, m = 0;
                if (!number(2, h)) return nullptr;
                if (*s == ':') ++s;
                number(2, m);
                tm->gmtoff = sign * (h * 3600 + m * 60);
                break;
            }
            case 'Z': while (std::isalpha(static_cast<unsigned char>(*s))) ++s; break;
            case 'n': case 't': while (std::isspace(static_cast<unsigned char>(*s))) ++s; break;
            case '%': if (*s++ != '%') return nullptr; break;
            default: return nullptr;
        }
    }
    return const_cast<char*>(s);
}

char* asctime_r_(const GuestTm* tm, char* out) {
    const std::string text = format_time("%a %b %e %H:%M:%S %Y\n", tm);
    std::memcpy(out, text.c_str(), text.size() + 1);
    return out;
}
char* asctime_(const GuestTm* tm) {
    thread_local char* buffer = nullptr;
    if (!buffer) buffer = static_cast<char*>(gmalloc(64));
    return asctime_r_(tm, buffer);
}
char* ctime_r_(const int64_t* t, char* out) {
    GuestTm tm;
    localtime_r_(t, &tm);
    return asctime_r_(&tm, out);
}
char* ctime_(const int64_t* t) {
    GuestTm tm;
    localtime_r_(t, &tm);
    return asctime_(&tm);
}

int timespec_get_(int64_t* ts, int base) {
    if (base != 1) return 0;  // TIME_UTC
    sys_raw(113, CLOCK_REALTIME_, reinterpret_cast<u64>(ts));
    return base;
}

}  // namespace

size_t strftime_for_wide(char* out, size_t max, const char* fmt, u64 tm) {
    return strftime_(out, max, fmt, reinterpret_cast<const GuestTm*>(tm));
}

void register_libc_time(HostLibrary& lib) {
    // tzname, timezone, daylight from the host's zone now.
    {
        int isdst = 0;
        const int64_t now = realtime_ns() / 1000000000;  // no guest thread exists yet
        const int64_t offset = local_offset(now, isdst);
        const os::ZoneOffsets zone = os::zone_offsets();
        auto name = [](int64_t off, bool dst) {
            char text[16];
            std::snprintf(text, sizeof text, "GMT%c%02lld:%02lld%s", off < 0 ? '-' : '+', static_cast<long long>((off < 0 ? -off : off) / 3600),
                          static_cast<long long>((off < 0 ? -off : off) % 3600 / 60), dst ? "" : "");
            const uint64_t at = guest_static(16, 1);
            std::memcpy(reinterpret_cast<void*>(at), text, std::strlen(text) + 1);
            return at;
        };
        g_zone_names[0] = name(zone.standard, false);
        g_zone_names[1] = name(zone.summer, true);
        (void)offset;
        g_tzname = lib.data("tzname", 16, 8);
        reinterpret_cast<uint64_t*>(g_tzname)[0] = g_zone_names[0];
        reinterpret_cast<uint64_t*>(g_tzname)[1] = g_zone_names[1];
        g_timezone = lib.data("timezone", 8, 8);
        *reinterpret_cast<int64_t*>(g_timezone) = -zone.standard;
        g_daylight = lib.data("daylight", 4, 4);
        *reinterpret_cast<int32_t*>(g_daylight) = zone.summer != zone.standard;
    }
    lib.fn<&time_>("time");
    lib.fn<&clock_gettime_>("clock_gettime");
    lib.fn<&clock_getres_>("clock_getres");
    lib.fn<&clock_settime_>("clock_settime");
    lib.fn<&clock_nanosleep_>("clock_nanosleep");
    lib.fn<&clock_getcpuclockid_>("clock_getcpuclockid");
    lib.fn<&gettimeofday_>("gettimeofday");
    lib.fn<&settimeofday_>("settimeofday");
    lib.fn<&nanosleep_>("nanosleep");
    lib.fn<&sleep_>("sleep");
    lib.fn<&usleep_>("usleep");
    lib.fn<&clock_>("clock");
    lib.fn<&times_>("times");
    lib.fn<&difftime_>("difftime");
    lib.fn<&gmtime_r_>("gmtime_r");
    lib.fn<&gmtime_r_>("gmtime64_r");
    lib.fn<&localtime_r_>("localtime_r");
    lib.fn<&localtime_r_>("localtime64_r");
    lib.fn<&gmtime_>("gmtime");
    lib.fn<&gmtime_>("gmtime64");
    lib.fn<&localtime_>("localtime");
    lib.fn<&localtime_>("localtime64");
    lib.fn<&timegm_>("timegm");
    lib.fn<&timegm_>("timegm64");
    lib.fn<&mktime_>("mktime");
    lib.fn<&mktime_>("mktime64");
    lib.fn<&tzset_>("tzset");
    lib.fn<&strftime_>("strftime");
    lib.fn<&strftime_l_>("strftime_l");
    lib.fn<&strptime_>("strptime");
    lib.fn<&asctime_>("asctime");
    lib.fn<&asctime_r_>("asctime_r");
    lib.fn<&ctime_>("ctime");
    lib.fn<&ctime_r_>("ctime_r");
    lib.fn<&timespec_get_>("timespec_get");
    syscall_export<85, int, int, int>(lib, "timerfd_create");
    syscall_export<86, int, int, int, u64, u64>(lib, "timerfd_settime");
    syscall_export<87, int, int, u64>(lib, "timerfd_gettime");
}

}  // namespace axrb::hle::libc
