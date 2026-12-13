#include "I18n.h"
#include "core/ConfigLoader.h"
#include <string.h>
#include <strings.h>
#include <ctype.h>

#if defined(HARDWARE_PROFILE_ESP32_DEV)
#pragma GCC optimize("Os")
#endif

extern ConfigLoader config;

Lang I18n::parseLang(const char* code) {
    if (!code) return Lang::FR;
    while (*code == ' ' || *code == '\t' || *code == '\r' || *code == '\n') {
        code++;
    }
    if (strncasecmp(code, "en", 2) == 0 && (code[2] == '\0' || code[2] == '_' || code[2] == '-' || isspace((unsigned char)code[2]))) {
        return Lang::EN;
    }
    if (strncasecmp(code, "es", 2) == 0 && (code[2] == '\0' || code[2] == '_' || code[2] == '-' || isspace((unsigned char)code[2]))) {
        return Lang::ES;
    }
    return Lang::FR;
}

Lang I18n::parseLang(const String& code) {
    return parseLang(code.c_str());
}

Lang I18n::getLang() {
    ConfigSnapshotGuard guard = config.acquireSnapshot();
    return parseLang(guard.get().system.lang.c_str());
}

const char* I18n::getLangCode(Lang l) {
    switch (l) {
        case Lang::EN: return "en";
        case Lang::ES: return "es";
        default: return "fr";
    }
}

const char* I18n::getWeatherDayLabel(int dayOfWeek, bool isToday, bool isTomorrow) {
    return getWeatherDayLabel(dayOfWeek, isToday, isTomorrow, getLang());
}

const char* I18n::getWeatherDayLabel(int dayOfWeek, bool isToday, bool isTomorrow, Lang l) {
    if (isToday) {
        switch (l) {
            case Lang::EN: return "TODAY";
            case Lang::ES: return "HOY";
            default: return "AUJ.";
        }
    }
    if (isTomorrow) {
        switch (l) {
            case Lang::EN: return "TOM.";
            case Lang::ES: return "MAÑ.";
            default: return "DEM.";
        }
    }
    
    switch (l) {
        case Lang::EN: {
            static const char* enDays[] = {"SUN", "MON", "TUE", "WED", "THU", "FRI", "SAT"};
            return enDays[dayOfWeek % 7];
        }
        case Lang::ES: {
            static const char* esDays[] = {"DOM", "LUN", "MAR", "MIÉ", "JUE", "VIE", "SÁB"};
            return esDays[dayOfWeek % 7];
        }
        default: {
            static const char* frDays[] = {"DIM", "LUN", "MAR", "MER", "JEU", "VEN", "SAM"};
            return frDays[dayOfWeek % 7];
        }
    }
}

// Long forms for wide panels. Accented capitals are avoided because the built-in 5x7 font has none.
const char* I18n::getWeatherDayLabelLong(int dayOfWeek, bool isToday, bool isTomorrow, Lang l) {
    if (isToday) {
        switch (l) {
            case Lang::EN: return "TODAY";
            case Lang::ES: return "HOY";
            default: return "AUJOURD'HUI";
        }
    }
    if (isTomorrow) {
        switch (l) {
            case Lang::EN: return "TOMORROW";
            case Lang::ES: return "MANANA";
            default: return "DEMAIN";
        }
    }
    switch (l) {
        case Lang::EN: {
            static const char* enDays[] = {"SUNDAY", "MONDAY", "TUESDAY", "WEDNESDAY", "THURSDAY", "FRIDAY", "SATURDAY"};
            return enDays[dayOfWeek % 7];
        }
        case Lang::ES: {
            static const char* esDays[] = {"DOMINGO", "LUNES", "MARTES", "MIERCOLES", "JUEVES", "VIERNES", "SABADO"};
            return esDays[dayOfWeek % 7];
        }
        default: {
            static const char* frDays[] = {"DIMANCHE", "LUNDI", "MARDI", "MERCREDI", "JEUDI", "VENDREDI", "SAMEDI"};
            return frDays[dayOfWeek % 7];
        }
    }
}

const char* I18n::getNowLabel(Lang l) {
    return (l == Lang::EN) ? "NOW" : (l == Lang::ES) ? "AHORA" : "ACTU.";
}

const char* I18n::getConditionLabel(int group, bool longForm, Lang l) {
    // Same table as the RPi firmware, accents folded because the panel fonts are ASCII only.
    static const char* const kShort[3][14] = {
        // FR
        {"Clair", "Soleil", "Nuageux", "Couvert", "Brouil.", "Except.", "Pluie", "Averse",
         "Orage", "Orage+pl.", "Neige", "Neige fond.", "Grele", "Venteux"},
        // EN
        {"Clear", "Sunny", "Pt cloudy", "Cloudy", "Fog", "Unusual", "Rain", "Hvy rain",
         "Storm", "Storm+rain", "Snow", "Sleet", "Hail", "Windy"},
        // ES
        {"Despejado", "Sol", "Nubes", "Nublado", "Niebla", "Inusual", "Lluvia", "Aguacero",
         "Tormenta", "Torm.+lluv.", "Nieve", "Aguanieve", "Granizo", "Viento"},
    };
    static const char* const kLong[3][14] = {
        {"Degage", "Ensoleille", "Partiellement nuageux", "Couvert", "Brouillard", "Exceptionnel", "Pluie",
         "Forte pluie", "Orage", "Orage et pluie", "Neige", "Neige fondue", "Grele", "Venteux"},
        {"Clear", "Sunny", "Partly cloudy", "Cloudy", "Fog", "Unusual", "Rain",
         "Heavy rain", "Storm", "Storm + rain", "Snow", "Sleet", "Hail", "Windy"},
        {"Despejado", "Soleado", "Parcialmente nublado", "Nublado", "Niebla", "Inusual", "Lluvia",
         "Lluvia fuerte", "Tormenta", "Tormenta y lluvia", "Nieve", "Aguanieve", "Granizo", "Ventoso"},
    };
    if (group < 0 || group > 13) return "";
    int li = (l == Lang::EN) ? 1 : (l == Lang::ES) ? 2 : 0;
    return longForm ? kLong[li][group] : kShort[li][group];
}

namespace {

uint8_t classifyWeatherRaw(const String& raw) {
    String lower = raw;
    lower.toLowerCase();
    if (lower.indexOf("clear") >= 0 || lower.indexOf("sun") >= 0) return 0;
    if (lower.indexOf("few clouds") >= 0 || lower.indexOf("scattered") >= 0) return 1;
    if (lower.indexOf("overcast") >= 0) return 2;
    if (lower.indexOf("cloud") >= 0) return 3;
    if (lower.indexOf("thunder") >= 0 || lower.indexOf("storm") >= 0) return 4;
    if (lower.indexOf("drizzle") >= 0) return 5;
    if (lower.indexOf("rain") >= 0) return 6;
    if (lower.indexOf("snow") >= 0) return 7;
    if (lower.indexOf("mist") >= 0) return 8;
    if (lower.indexOf("fog") >= 0) return 9;
    return 10;
}

inline int langIdxFrEnEs(Lang l) {
    return (l == Lang::EN) ? 1 : (l == Lang::ES) ? 2 : 0;
}

} // namespace

String I18n::getWeatherConditionLong(const String& raw, Lang l) {
    static const char* const kTbl[3][11] = {
        {"Soleil", "Eclaircies", "Couvert", "Nuageux", "Orage", "Bruine", "Pluie", "Neige", "Brume", "Brouillard", "Variable"},
        {"Clear", "Partly Cloudy", "Overcast", "Cloudy", "Thunderstorm", "Drizzle", "Rain", "Snow", "Mist", "Fog", "Clear"},
        {"Soleado", "Parcialmente Nublado", "Cubierto", "Nublado", "Tormenta", "Llovizna", "Lluvia", "Nieve", "Bruma", "Niebla", "Variable"},
    };
    return String(kTbl[langIdxFrEnEs(l)][classifyWeatherRaw(raw)]);
}

String I18n::getWeatherCondition(const String& raw) {
    return getWeatherCondition(raw, getLang());
}

String I18n::getWeatherCondition(const String& raw, Lang l) {
    static const char* const kTbl[3][11] = {
        {"Soleil", "Eclairc.", "Couvert", "Nuages", "Orage", "Bruine", "Pluie", "Neige", "Brume", "Brouill.", "Variable"},
        {"Clear", "P.Cloudy", "Overcast", "Clouds", "Storm", "Drizzle", "Rain", "Snow", "Mist", "Fog", "Clear"},
        {"Soleado", "Parcial", "Cubierto", "Nubes", "Torm.", "Lloviz.", "Lluvia", "Nieve", "Bruma", "Niebla", "Variable"},
    };
    return String(kTbl[langIdxFrEnEs(l)][classifyWeatherRaw(raw)]);
}

const char* I18n::getOutdoorLabel(Lang l) {
    return (l == Lang::EN) ? "OUTDOOR" : (l == Lang::ES) ? "EXTERIOR" : "EXTERIEUR";
}

const char* I18n::getIndoorLabel(Lang l) {
    return (l == Lang::EN) ? "IN:" : "INT:";
}

const char* I18n::getClimateLabel(Lang l) {
    return (l == Lang::EN) ? "CLIMATE" : (l == Lang::ES) ? "CLIMA" : "METEO";
}

std::vector<String> I18n::getWordClockLines(int hours, int minutes) {
    const int roundedM = (minutes / 5) * 5;
    const bool pastHalf = minutes > 30;
    const int displayH = (pastHalf && roundedM != 0) ? (hours + 1) % 24 : hours;
    const int readH = displayH % 12;
    const Lang l = getLang();

    int mIdx = 0; // 0:00, 1:5, 2:10, 3:15, 4:20, 5:25, 6:30, 7:-25, 8:-20, 9:-15, 10:-10, 11:-5
    if (roundedM == 0 || roundedM == 60) mIdx = 0;
    else if (roundedM == 30) mIdx = 6;
    else if (!pastHalf && roundedM >= 5 && roundedM <= 25) mIdx = roundedM / 5;
    else if (pastHalf) {
        const int diff = 60 - roundedM;
        mIdx = (diff == 25) ? 7 : (diff == 20) ? 8 : (diff == 15) ? 9 : (diff == 10) ? 10 : 11;
    }

    if (l == Lang::EN) {
        static const char* const kEnH[12] = {"?", "ONE", "TWO", "THREE", "FOUR", "FIVE", "SIX", "SEVEN", "EIGHT", "NINE", "TEN", "ELEVEN"};
        static const char* const kEnM[12] = {"O'CLOCK", "FIVE", "TEN", "A QUARTER", "TWENTY", "TWENTY-FIVE", "HALF", "TWENTY-FIVE", "TWENTY", "A QUARTER", "TEN", "FIVE"};
        const char* strH = (displayH == 0) ? "MIDNIGHT" : (displayH == 12) ? "NOON" : kEnH[readH];
        const char* strM = kEnM[mIdx];
        std::vector<String> lines;
        lines.push_back("IT IS");
        if (mIdx == 0) {
            lines.push_back(strH);
            if (displayH != 0 && displayH != 12) lines.push_back(strM);
        } else {
            lines.push_back(strM);
            lines.push_back(pastHalf ? "TO" : "PAST");
            lines.push_back(strH);
        }
        return lines;
    }

    if (l == Lang::ES) {
        static const char* const kEsH[12] = {"?", "LA UNA", "LAS DOS", "LAS TRES", "LAS CUATRO", "LAS CINCO", "LAS SEIS", "LAS SIETE", "LAS OCHO", "LAS NUEVE", "LAS DIEZ", "LAS ONCE"};
        static const char* const kEsM[12] = {"EN PUNTO", "Y CINCO", "Y DIEZ", "Y CUARTO", "Y VEINTE", "Y VEINTICINCO", "Y MEDIA", "MENOS VEINTICINCO", "MENOS VEINTE", "MENOS CUARTO", "MENOS DIEZ", "MENOS CINCO"};
        const char* strH = (displayH == 0) ? "MEDIANOCHE" : (displayH == 12) ? "MEDIODIA" : kEsH[readH];
        const char* strM = kEsM[mIdx];
        std::vector<String> lines;
        const bool isNoonOrMid = (displayH == 0 || displayH == 12);
        lines.push_back((isNoonOrMid || readH == 1) ? "ES LA" : "SON LAS");
        lines.push_back(strH);
        if (!isNoonOrMid || mIdx != 0) lines.push_back(strM);
        return lines;
    }

    static const char* const kFrH[12] = {"?", "UNE", "DEUX", "TROIS", "QUATRE", "CINQ", "SIX", "SEPT", "HUIT", "NEUF", "DIX", "ONZE"};
    static const char* const kFrM[12] = {"PILE", "CINQ", "DIX", "ET QUART", "VINGT", "VINGT-CINQ", "ET DEMIE", "MOINS VINGT-CINQ", "MOINS VINGT", "MOINS LE QUART", "MOINS DIX", "MOINS CINQ"};
    String hLine = (displayH == 0) ? "MINUIT" : (displayH == 12) ? "MIDI" : (String(kFrH[readH]) + ((readH == 1) ? " HEURE" : " HEURES"));
    return { "IL EST", hLine, kFrM[mIdx] };
}

const char* I18n::getNoiseLevelLabel(int level) {
    static const char* const kTbl[3][6] = {
        {"SILENCE", "PAISIBLE", "MODERE", "ELEVE", "BRUYANT", "ALERTE"},
        {"SILENCE", "PEACEFUL", "MODERATE", "HIGH", "LOUD", "ALERT"},
        {"SILENCIO", "TRANQUILO", "MODERADO", "ELEVADO", "RUIDOSO", "ALERTA"},
    };
    const int idx = (level >= 0 && level <= 4) ? level : 5;
    return kTbl[langIdxFrEnEs(getLang())][idx];
}

const char* I18n::getGNewsStatusLabel(uint8_t status) {
    return getGNewsStatusLabel(status, getLang());
}

const char* I18n::getGNewsStatusLabel(uint8_t status, Lang l) {
    switch (status) {
        case 1: // EMPTY_KEY
            switch (l) {
                case Lang::EN: return "API KEY REQUIRED";
                case Lang::ES: return "CLAVE API REQUERIDA";
                default: return "CLE API REQUISE";
            }
        case 2: // INVALID_KEY
            switch (l) {
                case Lang::EN: return "INVALID API KEY";
                case Lang::ES: return "CLAVE API INVALIDA";
                default: return "CLE API INVALIDE";
            }
        case 3: // RATE_LIMITED
            switch (l) {
                case Lang::EN: return "RATE LIMITED";
                case Lang::ES: return "LIMITE SUPERADO";
                default: return "LIMITE ATTEINTE";
            }
        case 4: // NETWORK_ERROR
            switch (l) {
                case Lang::EN: return "NETWORK ERROR";
                case Lang::ES: return "ERROR DE RED";
                default: return "ERREUR RESEAU";
            }
        case 5: // LOADING
            switch (l) {
                case Lang::EN: return "LOADING...";
                case Lang::ES: return "CARGANDO...";
                default: return "CHARGEMENT...";
            }
        default:
            return "GNEWS LIVE";
    }
}


// ---------------------------------------------------------------------------
// Dates and spoken time
// ---------------------------------------------------------------------------

const char* I18n::getMonthLabel(int month0, Lang l) {
    static const char* en[] = { "JAN", "FEB", "MAR", "APR", "MAY", "JUN",
                                "JUL", "AUG", "SEP", "OCT", "NOV", "DEC" };
    static const char* fr[] = { "JANV", "FEVR", "MARS", "AVR", "MAI", "JUIN",
                                "JUIL", "AOUT", "SEPT", "OCT", "NOV", "DEC" };
    static const char* es[] = { "ENE", "FEB", "MAR", "ABR", "MAY", "JUN",
                                "JUL", "AGO", "SEP", "OCT", "NOV", "DIC" };
    int i = ((month0 % 12) + 12) % 12;
    switch (l) {
        case Lang::FR: return fr[i];
        case Lang::ES: return es[i];
        default: return en[i];
    }
}

void I18n::getDateLine(int weekday, int month0, int day, Lang l, char* out, size_t outSize) {
    if (!out || outSize == 0) return;
    static const char* enDays[] = { "SUN", "MON", "TUE", "WED", "THU", "FRI", "SAT" };
    static const char* frDays[] = { "DIM", "LUN", "MAR", "MER", "JEU", "VEN", "SAM" };
    static const char* esDays[] = { "DOM", "LUN", "MAR", "MIE", "JUE", "VIE", "SAB" };
    int wd = ((weekday % 7) + 7) % 7;
    const char* dayName = (l == Lang::FR) ? frDays[wd] : (l == Lang::ES) ? esDays[wd] : enDays[wd];
    const char* monthName = getMonthLabel(month0, l);
    if (l == Lang::EN) {
        snprintf(out, outSize, "%s %s %d", dayName, monthName, day);   // month before the day
    } else {
        snprintf(out, outSize, "%s %d %s", dayName, day, monthName);   // day before the month
    }
}

namespace {

const char* const EN_HOURS[13] = { "twelve", "one", "two", "three", "four", "five", "six",
                                   "seven", "eight", "nine", "ten", "eleven", "twelve" };
const char* const EN_UNITS[20] = { "zero", "one", "two", "three", "four", "five", "six", "seven",
                                   "eight", "nine", "ten", "eleven", "twelve", "thirteen",
                                   "fourteen", "fifteen", "sixteen", "seventeen", "eighteen",
                                   "nineteen" };
const char* const EN_TENS[6] = { "", "ten", "twenty", "thirty", "forty", "fifty" };

const char* const FR_HOURS[13] = { "minuit", "une", "deux", "trois", "quatre", "cinq", "six",
                                   "sept", "huit", "neuf", "dix", "onze", "midi" };
const char* const FR_UNITS[20] = { "zero", "une", "deux", "trois", "quatre", "cinq", "six", "sept",
                                   "huit", "neuf", "dix", "onze", "douze", "treize", "quatorze",
                                   "quinze", "seize", "dix-sept", "dix-huit", "dix-neuf" };
const char* const FR_TENS[6] = { "", "dix", "vingt", "trente", "quarante", "cinquante" };

const char* const ES_HOURS[13] = { "doce", "una", "dos", "tres", "cuatro", "cinco", "seis",
                                   "siete", "ocho", "nueve", "diez", "once", "doce" };
const char* const ES_UNITS[20] = { "cero", "uno", "dos", "tres", "cuatro", "cinco", "seis", "siete",
                                   "ocho", "nueve", "diez", "once", "doce", "trece", "catorce",
                                   "quince", "dieciseis", "diecisiete", "dieciocho", "diecinueve" };
const char* const ES_TENS[6] = { "", "diez", "veinte", "treinta", "cuarenta", "cincuenta" };

/// Spell a minute count into `out`. Everything here is snprintf into the caller's buffer, so the
/// face can redraw without a heap allocation on the render core.
void spellMinutes(int m, Lang l, char* out, size_t n) {
    if (!out || n == 0) return;
    if (m < 20) {
        snprintf(out, n, "%s", (l == Lang::FR) ? FR_UNITS[m] : (l == Lang::ES) ? ES_UNITS[m] : EN_UNITS[m]);
        return;
    }
    int tens = m / 10, units = m % 10;
    const char* tensWord = (l == Lang::FR) ? FR_TENS[tens] : (l == Lang::ES) ? ES_TENS[tens] : EN_TENS[tens];
    if (units == 0) {
        snprintf(out, n, "%s", tensWord);
        return;
    }
    const char* unitWord = (l == Lang::FR) ? FR_UNITS[units] : (l == Lang::ES) ? ES_UNITS[units] : EN_UNITS[units];
    if (l == Lang::FR) {
        // vingt et une, trente-deux
        snprintf(out, n, (units == 1) ? "%s et %s" : "%s-%s", tensWord, unitWord);
        return;
    }
    if (l == Lang::ES) {
        // veintiuno is one word; from thirty on it is "treinta y uno"
        if (tens == 2) snprintf(out, n, "veinti%s", unitWord);
        else           snprintf(out, n, "%s y %s", tensWord, unitWord);
        return;
    }
    snprintf(out, n, "%s %s", tensWord, unitWord);
}

}  // namespace

void I18n::getSpokenTime(int hours, int minutes, Lang l,
                         char* hourWords, size_t hourSize,
                         char* minuteWords, size_t minuteSize) {
    if (!hourWords || hourSize == 0 || !minuteWords || minuteSize == 0) return;
    hourWords[0] = '\0';
    minuteWords[0] = '\0';

    int h24 = ((hours % 24) + 24) % 24;
    int m = ((minutes % 60) + 60) % 60;
    int h12 = h24 % 12;
    char mins[24];

    if (l == Lang::FR) {
        // "huit" / "heures cinq", with midi and minuit on the hour.
        if (m == 0 && (h24 == 0 || h24 == 12)) {
            snprintf(hourWords, hourSize, "%s", (h24 == 0) ? "minuit" : "midi");
            return;
        }
        snprintf(hourWords, hourSize, "%s", FR_HOURS[(h12 == 0) ? ((h24 == 0) ? 0 : 12) : h12]);
        if (m == 0)       snprintf(minuteWords, minuteSize, "heures");
        else if (m == 15) snprintf(minuteWords, minuteSize, "heures et quart");
        else if (m == 30) snprintf(minuteWords, minuteSize, "heures et demie");
        else if (m == 45) snprintf(minuteWords, minuteSize, "heures quarante-cinq");
        else {
            spellMinutes(m, l, mins, sizeof(mins));
            snprintf(minuteWords, minuteSize, "heures %s", mins);
        }
        return;
    }

    if (l == Lang::ES) {
        // "ocho" / "y cinco", with mediodia and medianoche on the hour.
        if (m == 0 && (h24 == 0 || h24 == 12)) {
            snprintf(hourWords, hourSize, "%s", (h24 == 0) ? "medianoche" : "mediodia");
            return;
        }
        snprintf(hourWords, hourSize, "%s", ES_HOURS[(h12 == 0) ? 0 : h12]);
        if (m == 0)       snprintf(minuteWords, minuteSize, "en punto");
        else if (m == 15) snprintf(minuteWords, minuteSize, "y cuarto");
        else if (m == 30) snprintf(minuteWords, minuteSize, "y media");
        else {
            spellMinutes(m, l, mins, sizeof(mins));
            snprintf(minuteWords, minuteSize, "y %s", mins);
        }
        return;
    }

    // English, the wording of the source face.
    if (m == 0 && h24 == 0)  { snprintf(hourWords, hourSize, "midnight"); return; }
    if (m == 0 && h24 == 12) { snprintf(hourWords, hourSize, "noon"); return; }
    snprintf(hourWords, hourSize, "%s", EN_HOURS[(h12 == 0) ? 0 : h12]);
    if (m == 0)       snprintf(minuteWords, minuteSize, "o'clock");
    else if (m == 30) snprintf(minuteWords, minuteSize, "%s", (h24 == 0 || h24 == 12) ? "thirty" : "a half");
    else if (m < 10)  snprintf(minuteWords, minuteSize, "oh %s", EN_UNITS[m]);
    else {
        spellMinutes(m, l, mins, sizeof(mins));
        snprintf(minuteWords, minuteSize, "%s", mins);
    }
}

namespace {
void replaceTokenInBuffer(char* buf, size_t maxLen, const char* from, const char* to) {
    if (!buf || !from || !to || !*from) return;
    char* pos = strstr(buf, from);
    if (!pos) return;
    size_t fromLen = strlen(from);
    char tmp[128];
    size_t prefixLen = (size_t)(pos - buf);
    if (prefixLen >= sizeof(tmp)) prefixLen = sizeof(tmp) - 1;
    memcpy(tmp, buf, prefixLen);
    tmp[prefixLen] = '\0';
    strncat(tmp, to, sizeof(tmp) - strlen(tmp) - 1);
    strncat(tmp, pos + fromLen, sizeof(tmp) - strlen(tmp) - 1);
    strncpy(buf, tmp, maxLen - 1);
    buf[maxLen - 1] = '\0';
}

bool containsIgnoreCase(const char* haystack, const char* needle) {
    if (!haystack || !needle || !*needle) return false;
    size_t nLen = strlen(needle);
    for (const char* p = haystack; *p; ++p) {
        if (strncasecmp(p, needle, nLen) == 0) return true;
    }
    return false;
}
} // namespace

void I18n::formatLocalizedDate(char* dest, size_t maxLen, const char* format, const struct tm* timeinfo, Lang l) {
    if (!dest || maxLen == 0) return;
    if (!format || !timeinfo) {
        dest[0] = '\0';
        return;
    }
    char buf[128];
    strftime(buf, sizeof(buf), format, timeinfo);
    if (l == Lang::EN) {
        strncpy(dest, buf, maxLen - 1);
        dest[maxLen - 1] = '\0';
        return;
    }

    static const char* DAYS_SHORT_EN[] = {"Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat"};
    static const char* DAYS_LONG_EN[] = {"Sunday", "Monday", "Tuesday", "Wednesday", "Thursday", "Friday", "Saturday"};
    static const char* MONTHS_SHORT_EN[] = {"Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};
    static const char* MONTHS_LONG_EN[] = {"January", "February", "March", "April", "May", "June", "July", "August", "September", "October", "November", "December"};

    static const char* DAYS_SHORT_FR[] = {"Dim", "Lun", "Mar", "Mer", "Jeu", "Ven", "Sam"};
    static const char* DAYS_LONG_FR[] = {"Dimanche", "Lundi", "Mardi", "Mercredi", "Jeudi", "Vendredi", "Samedi"};
    static const char* MONTHS_SHORT_FR[] = {"Jan", "Fev", "Mar", "Avr", "Mai", "Juin", "Juil", "Aout", "Sep", "Oct", "Nov", "Dec"};
    static const char* MONTHS_LONG_FR[] = {"Janvier", "Fevrier", "Mars", "Avril", "Mai", "Juin", "Juillet", "Aout", "Septembre", "Octobre", "Novembre", "Decembre"};

    static const char* DAYS_SHORT_ES[] = {"Dom", "Lun", "Mar", "Mie", "Jue", "Vie", "Sab"};
    static const char* DAYS_LONG_ES[] = {"Domingo", "Lunes", "Martes", "Miercoles", "Jueves", "Viernes", "Sabado"};
    static const char* MONTHS_SHORT_ES[] = {"Ene", "Feb", "Mar", "Abr", "May", "Jun", "Jul", "Ago", "Sep", "Oct", "Nov", "Dic"};
    static const char* MONTHS_LONG_ES[] = {"Enero", "Febrero", "Marzo", "Abril", "Mayo", "Junio", "Julio", "Agosto", "Septiembre", "Octubre", "Noviembre", "Diciembre"};

    int wday = timeinfo->tm_wday;
    int mon = timeinfo->tm_mon;
    if (wday >= 0 && wday < 7) {
        if (l == Lang::FR) {
            replaceTokenInBuffer(buf, sizeof(buf), DAYS_LONG_EN[wday], DAYS_LONG_FR[wday]);
            replaceTokenInBuffer(buf, sizeof(buf), DAYS_SHORT_EN[wday], DAYS_SHORT_FR[wday]);
        } else if (l == Lang::ES) {
            replaceTokenInBuffer(buf, sizeof(buf), DAYS_LONG_EN[wday], DAYS_LONG_ES[wday]);
            replaceTokenInBuffer(buf, sizeof(buf), DAYS_SHORT_EN[wday], DAYS_SHORT_ES[wday]);
        }
    }
    if (mon >= 0 && mon < 12) {
        if (l == Lang::FR) {
            replaceTokenInBuffer(buf, sizeof(buf), MONTHS_LONG_EN[mon], MONTHS_LONG_FR[mon]);
            replaceTokenInBuffer(buf, sizeof(buf), MONTHS_SHORT_EN[mon], MONTHS_SHORT_FR[mon]);
        } else if (l == Lang::ES) {
            replaceTokenInBuffer(buf, sizeof(buf), MONTHS_LONG_EN[mon], MONTHS_LONG_ES[mon]);
            replaceTokenInBuffer(buf, sizeof(buf), MONTHS_SHORT_EN[mon], MONTHS_SHORT_ES[mon]);
        }
    }
    strncpy(dest, buf, maxLen - 1);
    dest[maxLen - 1] = '\0';
}

const char* I18n::getNoDataLabel(Lang l) {
    return (l == Lang::FR) ? "PAS DE DONNEES" : (l == Lang::ES) ? "SIN DATOS" : "NO DATA";
}

const char* I18n::getConnectingLabel(Lang l) {
    return (l == Lang::FR) ? "CONNEXION" : (l == Lang::ES) ? "CONECTANDO" : "CONNECTING";
}

const char* I18n::getWeatherLoadingLabel() {
    return getWeatherLoadingLabel(getLang());
}

const char* I18n::getWeatherLoadingLabel(Lang l) {
    return (l == Lang::FR) ? "METEO..." : (l == Lang::ES) ? "CLIMA..." : "WEATHER...";
}

const char* I18n::getIncomingSuffix(Lang l) {
    return (l == Lang::FR) ? " EN COURS..." : (l == Lang::ES) ? " CARGANDO..." : " INCOMING...";
}

const char* I18n::getNoConnectionLabel(Lang l) {
    return (l == Lang::FR) ? "PAS DE CONNEXION" : (l == Lang::ES) ? "SIN CONEXION" : "NO CONNECTION";
}

const char* I18n::getUnsupportedLabel(Lang l) {
    return (l == Lang::FR) ? "NON PRIS EN CHARGE" : (l == Lang::ES) ? "NO COMPATIBLE" : "UNSUPPORTED";
}

const char* I18n::getGNewsCategoryShort(const char* category) {
    return getGNewsCategoryShort(category, getLang());
}

const char* I18n::getGNewsCategoryShort(const char* category, Lang l) {
    if (!category) return "NEWS";
    if (containsIgnoreCase(category, "tech")) return "TECH";
    if (containsIgnoreCase(category, "sci")) return "SCI";
    if (containsIgnoreCase(category, "sport")) return "SPORT";
    if (containsIgnoreCase(category, "bus") || containsIgnoreCase(category, "fin") || containsIgnoreCase(category, "econ")) return "BIZ";
    if (containsIgnoreCase(category, "world") || containsIgnoreCase(category, "nation")) return "WORLD";
    if (containsIgnoreCase(category, "ent") || containsIgnoreCase(category, "art")) return "CULT";
    if (containsIgnoreCase(category, "heal")) {
        return (l == Lang::EN) ? "HEALTH" : (l == Lang::ES) ? "SALUD" : "SANTE";
    }
    return "NEWS";
}

const char* I18n::getShowcaseWarmingLabel(Lang l) {
    return (l == Lang::FR) ? "PREPARATION MEDIA..." : (l == Lang::ES) ? "PREPARANDO MEDIA..." : "PREPARING MEDIA...";
}

const char* I18n::getShowcaseOfflineLabel(Lang l) {
    return (l == Lang::FR) ? "SERVEUR SHOWCASE HORS-LIGNE" : (l == Lang::ES) ? "SERVIDOR SHOWCASE OFFLINE" : "SHOWCASE SERVER OFFLINE";
}

const char* I18n::getShowcaseUnconfiguredLabel(Lang l) {
    return (l == Lang::FR) ? "CONFIGURER URL SERVEUR" : (l == Lang::ES) ? "CONFIGURAR URL SERVIDOR" : "CONFIGURE SERVER URL";
}

const char* I18n::getWebUiLoadingTitleLabel(Lang l) {
    return (l == Lang::FR) ? "CHARGEMENT" : (l == Lang::ES) ? "CARGANDO" : "LOADING";
}

const char* I18n::getWebUiLoadingSubLabel(Lang l) {
    return (l == Lang::FR) ? "INTERFACE WEB..." : (l == Lang::ES) ? "INTERFAZ WEB..." : "WEB INTERFACE...";
}

const char* I18n::getAgendaTodayLabel(Lang l, bool shortForm) {
    if (shortForm) {
        return (l == Lang::EN) ? "TODAY" : (l == Lang::ES) ? "HOY" : "AUJ.";
    }
    return (l == Lang::EN) ? "TODAY" : (l == Lang::ES) ? "HOY" : "AUJOURD'HUI";
}

const char* I18n::getAgendaTomorrowLabel(Lang l, bool shortForm) {
    if (shortForm) {
        return (l == Lang::EN) ? "TOM." : (l == Lang::ES) ? "MAN." : "DEM.";
    }
    return (l == Lang::EN) ? "TOMORROW" : (l == Lang::ES) ? "MANANA" : "DEMAIN";
}

const char* I18n::getAgendaActiveNowLabel(Lang l) {
    return (l == Lang::EN) ? "NOW" : (l == Lang::ES) ? "EN CURSO" : "EN COURS";
}

void I18n::formatAgendaImminent(char* out, size_t outSize, int minutes, Lang l) {
    if (!out || outSize == 0) return;
    if (minutes < 0) minutes = 0;
    const char* fmt = (l == Lang::EN) ? "IN %d MIN" : (l == Lang::ES) ? "EN %d MIN" : "DANS %d MIN";
    snprintf(out, outSize, fmt, minutes);
}

void I18n::formatAgendaRelativeDays(char* out, size_t outSize, int days, Lang l) {
    if (!out || outSize == 0) return;
    if (days <= 0) {
        out[0] = '\0';
        return;
    }
    const char* fmt = (l == Lang::FR) ? "J+%d" : "+%dD";
    snprintf(out, outSize, fmt, days);
}

void I18n::formatAgendaDayBanner(int32_t eventDayIdx, int32_t curDayIdx, int weekday0, int dayOfMonth, int month1, Lang l, bool includeRelative, bool shortForm, char* out, size_t outSize) {
    if (!out || outSize == 0) return;
    int32_t diffDays = (curDayIdx > 0) ? (eventDayIdx - curDayIdx) : 0;
    if (curDayIdx > 0 && diffDays <= 0) {
        snprintf(out, outSize, "%s %02d/%02d", getAgendaTodayLabel(l, shortForm), dayOfMonth, month1);
        return;
    }
    if (curDayIdx > 0 && diffDays == 1) {
        snprintf(out, outSize, "%s %02d/%02d", getAgendaTomorrowLabel(l, shortForm), dayOfMonth, month1);
        return;
    }
    const char* wd = getWeatherDayLabel(weekday0, false, false, l);
    if (includeRelative && diffDays > 1) {
        char rel[12]{};
        formatAgendaRelativeDays(rel, sizeof(rel), static_cast<int>(diffDays), l);
        snprintf(out, outSize, "%s %02d/%02d (%s)", wd, dayOfMonth, month1, rel);
    } else {
        snprintf(out, outSize, "%s %02d/%02d", wd, dayOfMonth, month1);
    }
}

const char* I18n::getAgendaFreePlayLabel(Lang l, bool compact) {
    if (compact) {
        return (l == Lang::EN) ? "FREE PLAY" : (l == Lang::ES) ? "SIN EVENTOS" : "RIEN DE PREVU";
    }
    return (l == Lang::EN) ? "FREE PLAY - NO EVENTS" : (l == Lang::ES) ? "FREE PLAY - SIN EVENTOS" : "FREE PLAY - RIEN DE PREVU";
}

const char* I18n::getAgendaNextPrefix(Lang l) {
    return (l == Lang::EN) ? "NEXT:" : (l == Lang::ES) ? "SIG:" : "SUIV:";
}

const char* I18n::getAgendaAllDayLabel(Lang l) {
    return (l == Lang::EN) ? "ALL DAY" : (l == Lang::ES) ? "DIA" : "JOUR";
}

const char* I18n::getSyncHighScoresTitle(Lang l) {
    return (l == Lang::FR) ? "RECORDS ARCADE" : (l == Lang::ES) ? "RECORDS ARCADE" : "HIGH SCORES";
}

const char* I18n::getSyncNewRecordTitle(Lang l) {
    return (l == Lang::FR) ? "NOUVEAU RECORD !" : (l == Lang::ES) ? "NUEVO RECORD!" : "NEW RECORD!";
}

const char* I18n::getSyncAchievementTitle(Lang l) {
    return (l == Lang::FR) ? "SUCCES RETRO !" : (l == Lang::ES) ? "LOGRO RETRO!" : "ACHIEVEMENT!";
}

const char* I18n::getSyncUnlockedTitle(Lang l) {
    return (l == Lang::FR) ? "SUCCES DEBLOQUE !" : (l == Lang::ES) ? "LOGRO DESBLOQUEADO!" : "UNLOCKED!";
}


