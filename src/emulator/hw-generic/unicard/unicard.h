/* 
 * File:   unicard.h
 * Author: Michal Hucik <hucik@ordoz.com>
 *
 * Created on 21. června 2018, 16:08
 * 
 * 
 * ----------------------------- License -------------------------------------
 * 
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, either version 3 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 * 
 * You should have received a copy of the GNU General Public License
 * along with this program.  If not, see <http://www.gnu.org/licenses/>.
 * 
 * ---------------------------------------------------------------------------
 */


#ifndef UNICARD_H
#define UNICARD_H

#ifdef __cplusplus
extern "C" {
#endif

#define UNICARD_EMULATED

#include <stdio.h>
#include <stdint.h>
#include <glib.h>

#include "mzarch/mzarch_config.h"  /* MZ_PLATFORM_SUFFIX per-arch */

#ifdef UNICARD_EMULATED
#include "ff_result.h"
#include "ff_open_mode.h"
#include "unicard_sfn.h"  /* generátor FatFS 8.3 SFN aliasu */
#define _MAX_LFN    32  // maximalni povolena delka filename, vcetne terminatoru
#endif


    typedef struct st_UNICARD_FILE {
        char *filepath;
        FILE *fh;
        uint8_t mode;
    } st_UNICARD_FILE;


    /**
     * Informace o souboru/adresáři (mapování FatFS FILINFO).
     *
     * Slouží jako binární výstup příkazů cmdSTAT a cmdREADDIR. Layout
     * členů odpovídá tomu, co očekává guest SW přes data port:
     *   bytes 0-3:   fsize (DWORD, LE)
     *   bytes 4-5:   fdate (WORD, LE, FAT format: (year-1980)<<9 | month<<5 | day)
     *   bytes 6-7:   ftime (WORD, LE, FAT format: hour<<11 | min<<5 | sec/2)
     *   byte  8:     fattrib (AM_RDO/AM_HID/AM_SYS/AM_DIR/AM_ARC)
     *   bytes 9-21:  fname[13] (8.3 short jméno, 0x00 padded)
     *   byte  22:    strlen(lfname)
     *   bytes 23-N:  lfname[_MAX_LFN] (LFN, 0x00 padded; N = 22 + _MAX_LFN)
     *
     * Velikost serializovaného výstupu = 23 + _MAX_LFN bytů.
     */
    typedef struct st_UNICARD_FILINFO {
        uint32_t fsize;          /* velikost souboru v bytech */
        uint16_t fdate;          /* FAT date last modified */
        uint16_t ftime;          /* FAT time last modified */
        uint8_t fattrib;         /* atribut bity (AM_*) */
        char fname[13];          /* 8.3 jméno s 0x00 terminátorem */
        uint8_t lfn_strlen;      /* délka lfname (0..29) */
        char lfname[_MAX_LFN];   /* dlouhé jméno (LFN) */
    } st_UNICARD_FILINFO;


    /* FAT atribut bity (kompatibilní s FatFS AM_*) */
#define UNICARD_AM_RDO  0x01     /* Read-only */
#define UNICARD_AM_HID  0x02     /* Hidden */
#define UNICARD_AM_SYS  0x04     /* System */
#define UNICARD_AM_DIR  0x10     /* Directory */
#define UNICARD_AM_ARC  0x20     /* Archive */


    typedef struct st_UNICARD_DIR {
        char *dirpath;
        GDir *dh;
        int position; // pozice, kterou prave cteme (na nulte pozici vygenerujeme '..')

        /* Workaround pro bug v Unicard manager V2.11b:
         *
         * V2.11b crashuje při root FILELIST listingu, pokud první entry
         * od emu je file a v listingu je i adresář (= sort musi presunut
         * dir na pozici 0). V non-root scenari V2.11b sám vkládá ".."
         * entry na pozici 0 (dir), takže sort dir-na-pos-0 nepřesouvá
         * a bug se neaktivuje. V root chybi ".." → bug.
         *
         * Ochcávka: při root listingu (jen v uc3 simulaci), pokud
         * prescan zjistí že první entry je file, najdeme první dir
         * a uložíme ho do `forced_first_dir`. V `unicard_dir_read_filelist`
         * ten dir emitujeme jako PRVNÍ entry. Normální gdir read pak
         * ten dir skipne (matched podle name).
         *
         * Bez ochcávky: 2 file v root, 1 dir → file emitnut první →
         * V2.11b sort přesune dir na pos 0 → crash.
         */
        char *forced_first_dir;

        /* Kolizní kontext pro FatFS ~N číslování 8.3 aliasů (offset 9).
         * Buduje se inkrementálně v pořadí iterace readdir; init v
         * unicard_dir_open, clear v unicard_dir_close. */
        st_UNICARD_SFN_CTX sfn_ctx;
    } st_UNICARD_DIR;


    typedef struct st_UNICARD_RTC {
        uint8_t hour;
        uint8_t min;
        uint8_t sec;
        uint8_t day;
        uint16_t year;
        uint8_t month;
    } st_UNICARD_RTC;


    typedef enum en_UNICARD_CONNECTION {
        UNICARD_CONNECTION_DISCONNECTED = 0,
        UNICARD_CONNECTION_CONNECTED = 1
    } en_UNICARD_CONNECTION;


    /**
     * Volba simulované verze Unicard firmware.
     *
     * Ovlivňuje chování několika UNIMGR příkazů (cmdREV, cmdREVD,
     * cmdFDDMOUNT / cmdMOUNT, cmdGETCWD) a obsah SD runtime souborů
     * (mgr.mzf vs mgr800.mzf / mgr1500.mzf).
     *
     * - UNICARD_FW_UC1: originální MZ800UKP1 firmware revize 60.
     *   Dostupné jen na MZ-800. Manager V2.4.
     * - UNICARD_FW_UC3: komunitní fork Unicard3 v0.26 subtype 3.
     *   Dostupné na všech platformách (MZ-800, MZ-700, MZ-1500, ...).
     *   Manager V2.11.
     *
     * Změna za běhu způsobí force disconnect + reconnect Unicardu
     * (nelze průběžně přepínat při otevřeném souboru či běžícím
     * příkazu - klient by viděl nekonzistentní stav).
     */
    typedef enum en_UNICARD_FW {
        UNICARD_FW_UC1 = 0,
        UNICARD_FW_UC3 = 1
    } en_UNICARD_FW;


    /* uc3 firmware verze (sdílené konstanty pro cmdREV a cmdREVD).
     * MAJOR.MINOR odpovídá app_version_t z unicard-newmgr/.../version.h.
     * Při bumpu uc3 verze upravit zde. */
    #define UNICARD_FW_UC3_MAJOR    0       /* APP_VER_MAJOR */
    #define UNICARD_FW_UC3_MINOR    26      /* APP_VER_MINOR */
    #define UNICARD_FW_UC3_SUBTYPE  3       /* APP_VER_SUBTYPE */

    /* uc3 v0.37: firmware mk3b s rozšířením UC API rev 2 (INFO 95h revize 2,
     * opravy chyb fw 0.26, GETCONFIG/SETCONFIG, MOUNTS, COPY, RESTART, cloud:,
     * RKEY; UC-UniMgr docs/api.md). Jen MZ-800 (firmware 0.27+ je jen pro MZ-800). */
    #define UNICARD_FW_UC3_REV2_MINOR 37


    /**
     * Global state pro pending runtime-mismatch dialog.
     *
     * Nastaveno v unicard_set_connected pokud byla detekována mismatch
     * mezi obsahem SD runtime a aktuální fw_emulated. UI vrstva
     * (menu_unicard.cpp) v dalším render frame otevře modal dialog
     * s nabídkou {Reinit, Continue, Cancel}.
     *
     * Hodnoty:
     *   0                                   = žádný pending dialog
     *   UNICARD_RUNTIME_CHECK_DETECTED_UC1  = SD má uc1 ale fw je uc3
     *   UNICARD_RUNTIME_CHECK_DETECTED_UC3  = SD má uc3 ale fw je uc1
     *   UNICARD_RUNTIME_CHECK_UNKNOWN       = SD nemá žádný MGR
     */
    extern int g_unicard_runtime_mismatch_pending;

    /**
     * @brief Který FDC řadič spravuje Unicard API (mount DSK do FDC).
     *
     * Unicard API příkazy pro FDD mount/umount se propagují do zvolené
     * instance FDC. NONE = příkazy se nepropagují (Unicard FDD operace
     * jsou no-op). Změna nastavení ovlivní jen budoucí operace - již
     * namountované obrazy zůstávají beze změny.
     */
    typedef enum en_UNICARD_MANAGED_FDC {
        UNICARD_MANAGED_FDC_NONE = 0, /**< Unicard FDD příkazy se nepropagují. */
        UNICARD_MANAGED_FDC_FDC0 = 1, /**< Primární FDC (porty 0xD8-0xDF). Default. */
        UNICARD_MANAGED_FDC_FDC1 = 2  /**< Sekundární FDC (porty 0x58-0x5F). */
    } en_UNICARD_MANAGED_FDC;

    typedef struct st_UNICARD {
        en_UNICARD_CONNECTION connected;
        //char *sd_root;
        char *work_dir; // na unikarte je to vlastnost FatFS
        int readonly;   /* R/O režim emulované SD karty (1 = blokovat zápisy) */

        /* Volba simulované verze firmware (uc1 / uc3). Default UC3.
         * Na ne-MZ-800 platformách je vždy UC3 (uc1 jen na MZ-800). */
        en_UNICARD_FW fw_emulated;

        /* Pokud true (default), při Connect se ověří, zda obsah
         * {SD}/unicard/ odpovídá nastavené verzi firmware (mgr.mzf
         * pro uc1, mgr800.mzf/mgr1500.mzf pro uc3). Mismatch
         * triggeruje dialog s nabídkou reinicializace. */
        int runtime_check_on_connect;

        /* Který FDC řadič spravuje Unicard API (en_UNICARD_MANAGED_FDC).
         * Default FDC0. Typ int kvůli cfgelement INT bind. */
        int managed_fdc;

        /* Verze firmware uc3: UNICARD_FW_UC3_MINOR (v0.26, default) nebo
         * UNICARD_FW_UC3_REV2_MINOR (v0.37 s UC API rev 2, jen MZ-800).
         * Bez uc3 se neuplatní. INI uc3_version (KEYWORD v0.26 / v0.37). */
        int uc3_version;

        /* Hodiny karty = místní čas hostitele + rtc_offset (sekundy).
         * Nastavuje cmdRTCSETD/cmdRTCSETT (uc3), platí do konce běhu
         * emulátoru. */
        gint64 rtc_offset;
    } st_UNICARD;

    extern st_UNICARD g_unicard;

    extern void unicard_init ( void );
    extern void unicard_exit ( void );
    extern void unicard_reset ( void );
    /**
     * @brief The host path of the QD image the card boots from (the firmware's emu_QD_init).
     *
     * The firmware opens the image named in {SD}/unicard/qd.cfg (written by MOUNT of the unit Q; a relative path
     * from the SD root) at power on, at a reset of the MZ and after MOUNT of the unit Q; without qd.cfg the card
     * has no QD. The emulation then takes its own {SD}/unicard/mzfloader.mzq (the SD cards it sets up have no
     * qd.cfg). Not connected: an empty string.
     *
     * @param from_cfg when not NULL: 1 = the path comes from qd.cfg (a missing image = no QD, as on the card)
     * @return the path (g_free); an empty string = no QD
     */
    extern char* unicard_get_qd_image_filepath ( int *from_cfg );
    /** @brief Opens the card's QD image again (MOUNT of the unit Q, a reset of the MZ) if the QD is the card's. */
    extern void unicard_qd_reload ( void );
    extern void unicard_set_connected ( en_UNICARD_CONNECTION conn );

    /**
     * @brief Vrátí, který FDC řadič Unicard API spravuje.
     * @return en_UNICARD_MANAGED_FDC (NONE / FDC0 / FDC1).
     */
    extern en_UNICARD_MANAGED_FDC unicard_get_managed_fdc ( void );

    /**
     * @brief Nastaví, který FDC řadič Unicard API spravuje.
     *
     * Ovlivní jen budoucí FDD operace; již namountované obrazy zůstávají.
     * Hodnota se persistuje do INI (cfg klíč `managed_fdc`).
     *
     * @param managed_fdc NONE / FDC0 / FDC1.
     */
    extern void unicard_set_managed_fdc ( en_UNICARD_MANAGED_FDC managed_fdc );

    /**
     * @brief Kořen SD karty na hostiteli.
     *
     * Relativní hodnota prvku INI `sd_root` (výchozí UNICARD_DEFAULT_SD_ROOT)
     * se převádí vůči konfiguračnímu adresáři (`--cfg-dir`, jinak adresář
     * programu), ne vůči aktuálnímu adresáři procesu; absolutní cesta
     * platí beze změny.
     *
     * @return Neprázdná cesta; vlastní ji modul, NEUVOLŇOVAT. Platí do
     *         další změny kořene (unicard_set_sd_root_dirpath()).
     */
    extern char* unicard_get_sd_root_dirpath ( void );

    /**
     * @brief Nastaví kořen SD karty (uloží se do INI tak, jak je zadaný).
     *
     * @param dirpath Cesta (relativní vůči cfg_dir, nebo absolutní);
     *                NULL nebo "" = beze změny.
     * @post unicard_get_sd_root_dirpath() vrací převedenou cestu; dřívější
     *       ukazatel z getteru je neplatný.
     * @pre Emu vlákno (zásah unicard_request) nebo inicializace.
     */
    extern void unicard_set_sd_root_dirpath ( char *dirpath );

    /**
     * Vrátí aktuální simulovanou verzi Unicard firmware.
     *
     * @return UNICARD_FW_UC1 nebo UNICARD_FW_UC3
     */
    extern en_UNICARD_FW unicard_get_fw ( void );

    /**
     * Nastaví simulovanou verzi Unicard firmware.
     *
     * Pokud je nová hodnota odlišná od aktuální a Unicard je právě
     * connected, provede force disconnect + reconnect (otevřené file
     * handles se zavřou). Důvod: dispatch logika několika UNIMGR
     * příkazů (cmdREV, cmdREVD, cmdMOUNT, cmdGETCWD) závisí na verzi;
     * průběžné přepnutí by klientovi dalo nekonzistentní pohled.
     *
     * Na ne-MZ-800 platformách hodnota UNICARD_FW_UC1 není povolena
     * (volání se ignoruje, FW zůstane UC3).
     *
     * @param fw nová verze
     */
    extern void unicard_set_fw ( en_UNICARD_FW fw );

    /**
     * Vrátí pc_type hodnotu pro cmdREVD odpověď v uc3 režimu podle
     * aktuální mzarch platformy.
     *
     * Mapování (sjednoceno s app_version.pc_type v unicard-newmgr
     * version.h):
     *   MZ-800   -> 0  (PCTYPE_MZ800)
     *   MZ-1500  -> 3  (PCTYPE_MZ1500)
     *   MZ-700   -> 4  (PCTYPE_MZ700)
     *   MZ-2500  -> 5  (PCTYPE_MZ2500, pokud emulujeme)
     *   MZX      -> 6  (PCTYPE_MZX, pokud emulujeme)
     *
     * Pro neznámou mzarch vrátí 0 (= MZ-800 default).
     *
     * @return uint8_t pc_type
     */
    extern uint8_t unicard_get_uc3_pc_type ( void );

    /**
     * Výsledek detekce verze runtime v {SD}/unicard/.
     *
     * Slouží pro vyhodnocení shody s aktuálním g_unicard.fw_emulated
     * při Connect.
     */
    typedef enum en_UNICARD_RUNTIME_CHECK {
        /// SD/unicard/ neexistuje (= prvotní setup, install bez dotazu)
        UNICARD_RUNTIME_CHECK_NO_DIR = 0,
        /// SD/unicard/ existuje, runtime je uc1 (mgr.mzf)
        UNICARD_RUNTIME_CHECK_DETECTED_UC1 = 1,
        /// SD/unicard/ existuje, runtime je uc3 (mgr800/700/1500.mzf)
        UNICARD_RUNTIME_CHECK_DETECTED_UC3 = 2,
        /// SD/unicard/ existuje, ale žádný známý MGR soubor v něm
        UNICARD_RUNTIME_CHECK_UNKNOWN = 3
    } en_UNICARD_RUNTIME_CHECK;

    /**
     * Detekuje verzi runtime v {SD}/unicard/ podle existence MGR souboru.
     *
     * Konkrétní mapování:
     *   mgr.mzf  -> uc1 (V2.4)
     *   mgr800.mzf / mgr1500.mzf / mgr700.mzf -> uc3 (V2.11b)
     *
     * Pokud existují MGR souboru obou variant najednou (přechodový stav,
     * nedoporučený), priorita: uc3 (= novější). Detekce filemask
     * odpovídá per-mzarch (na MZ-800 hledá mgr800.mzf, ne mgr1500.mzf).
     *
     * @return en_UNICARD_RUNTIME_CHECK hodnota
     */
    extern en_UNICARD_RUNTIME_CHECK unicard_detect_runtime_fw ( void );

    /**
     * Smaže všechny MGR varianty v {SD}/unicard/ a znovu zavolá
     * init který nainstaluje MGR odpovídající požadovanému `fw` +
     * ostatní runtime soubory (mzfloader.mzq, mzfloader.cfg).
     *
     * Volba `fw` je nezávislá na aktuálním g_unicard.fw_emulated -
     * dovoluje uživateli z menu nainstalovat verzi, kterou aktivně
     * nesimuluje (např. pro testovací scénáře).
     *
     * Předpoklady: platný SD root path (Unicard nemusí být CONNECTED,
     * funkce čte path z config přímo).
     *
     * @param fw  UNICARD_FW_UC1 nebo UNICARD_FW_UC3
     * @return EXIT_SUCCESS / EXIT_FAILURE
     */
    extern int unicard_reinit_sd_for_fw ( en_UNICARD_FW fw );

    /**
     * Convenience wrapper - smaže MGR varianty a nainstaluje verzi
     * odpovídající aktuálnímu g_unicard.fw_emulated.
     *
     * Ekvivalent: unicard_reinit_sd_for_fw(g_unicard.fw_emulated).
     */
    extern int unicard_reinit_sd_for_current_fw ( void );

    /**
     * One-shot bypass runtime check pro příští unicard_set_connected.
     *
     * Použito v mismatch dialogu při volbě "Continue" - user chce
     * pokračovat s vědomě mismatchnutým SD obsahem; bez bypassu by
     * příští set_connected znovu detekoval mismatch a otevřel dialog
     * (nekonečná smyčka).
     */
    extern void unicard_bypass_runtime_check_once ( void );

    /**
     * Vrátí 1 pokud je zapnutá kontrola shody SD runtime s nastavenou
     * verzí firmware při Connect, 0 jinak.
     */
    extern int unicard_get_runtime_check_on_connect ( void );

    /**
     * Zabalí MZF data do MZQ (QD image) wrapperu kompatibilního s
     * Unicard boot loaderem.
     *
     * MZF -> MZQ je lossless ZA cenu truncate description z 90 B
     * (standardní MZF) na 38 B (kapacita MZQ MZF_HEAD bloku). Bajty
     * description 38..89 jsou DROP. Pro typický MZF kde description
     * je padding nulami to neva.
     *
     * MZQ layout (viz qdisk.h struct st_QDISK_*):
     *   [0..7]    QD_HEADER 8 B
     *   [8..81]   MZF_HEAD block 74 B (= 4B sign + 1B + 2B + 64B MZF
     *             header + 3B "CRC" placeholder)
     *   [82..]    MZF_BODY block (4B sign + 1B + 2B body_size + body
     *             + 3B "CRC")
     *
     * Výsledná velikost MZQ = 92 + body_size bajtů.
     *
     * CRC pole jsou placeholder "CRC" (literální ASCII), ne reálný
     * checksum - shoduje se se stávajícím konstantním mzfloader.mzq
     * (= emu/HW na CRC v MZQ nečeká).
     *
     * @param mzf_data    MZF binární data (128B header + body)
     * @param mzf_size    velikost MZF souboru (musí být >= 128)
     * @param out_buff    výstupní MZQ buffer (caller alokuje)
     * @param out_buff_size velikost out_buff (musí být >= 92 + body_size)
     * @return Velikost zapsaného MZQ image (= 92 + body_size).
     *         0 při chybě (neplatný MZF, malý buffer).
     */
    extern uint32_t unicard_make_mzq_from_mzf ( const uint8_t *mzf_data, uint32_t mzf_size,
                                                  uint8_t *out_buff, uint32_t out_buff_size );

    /**
     * Sestaví fallback MZQ image z embedded SDERR MZF pro situaci, kdy
     * {SD}/unicard/mzfloader.mzq neexistuje a chceme přesto bootovat.
     *
     * Volba zdrojového SDERR MZF:
     *   - mzarch MZ-1500            -> c_UNICARD_SDERR1500_MZF
     *   - mzarch MZ-800 i MZ-700    -> c_UNICARD_SDERR800_MZF
     *
     * Fallback platí pouze pro uc3 FW (V2.11b ekosystém). Pro uc1
     * firmware funkce vrací 0 - klasický UNIBOOT V2.0 nemá ekvivalentní
     * "chybový" loader, takže pro uc1 ponecháváme původní chybové
     * chování qdisk mountu.
     *
     * @param out_buff      výstupní MZQ buffer (caller alokuje)
     * @param out_buff_size velikost out_buff (musí být >= 92 + body_size
     *                      vybraného SDERR; pro existující SDERR-800
     *                      stačí ~1100 B, doporučeno >= 92 + 0x10000)
     * @return Velikost zapsaného MZQ image (>0), nebo 0 pokud fallback
     *         není aplikovatelný (uc1, malý buffer, neznámý mzarch).
     */
    extern uint32_t unicard_build_fallback_mzq ( uint8_t *out_buff, uint32_t out_buff_size );

    /**
     * Zapne/vypne kontrolu shody SD runtime s firmware verzí při Connect.
     *
     * @param enabled 1 = zapnout (default), 0 = vypnout
     */
    extern void unicard_set_runtime_check_on_connect ( int enabled );

    /**
     * Manuální reinicializace runtime souborů v {SD}/unicard/.
     *
     * Vytvoří chybějící mgr.mzf (resp. per-arch mgr1500.mzf),
     * mzfloader.mzq a mzfloader.cfg v {SD}/unicard/. Existující
     * soubory zůstávají nedotčené.
     *
     * Automatický init při unicard_set_connected běží jen pokud
     * neexistuje SD root - tato funkce je manuální cestou volaná
     * z topmenu (= "Reinitialize Runtime") když user chce obnovit
     * smazaný runtime soubor v existující SD struktuře.
     *
     * Předpoklady: Unicard musí být CONNECTED (= platný SD root path).
     *
     * @return  EXIT_SUCCESS / EXIT_FAILURE.
     */
    extern int unicard_reinit_sd_runtime ( void );

    extern void unicard_write_byte ( uint16_t port, uint8_t data );
    extern uint8_t unicard_read_byte ( uint16_t port );

    /**
     * @brief Aktuální čas pro RTC Unicardu (příkazy RTCGETD / RTCGETT).
     *
     * Mimo záznam a přehrání vstupů je to místní čas hostitele; při záznamu
     * a přehrání čas ze základu záznamu + emulovaného času
     * (replay_rtc_now()), aby přehrání vidělo stejné hodiny.
     *
     * @param[out] rtc Složky času (rok celý, měsíc 1-12).
     * @pre Emu vlákno.
     */
    extern void unicard_read_rtc ( st_UNICARD_RTC *rtc );

    /**
     * @brief Emuluje se UC API rev 2? (uc3 v0.37)
     * @return 1 ano, 0 ne
     */
    extern int unicard_get_api_rev2 ( void );

    /**
     * @brief Přepne verzi uc3 bez odpojení karty: 1 = v0.37 (UC API rev 2), 0 = v0.26.
     *
     * Pro testy; uživatelská změna jde přes unicard_set_uc3_version().
     */
    extern void unicard_set_api_rev2 ( int on );

    /**
     * @brief Minor verze emulovaného firmware uc3 (REVD, REV, STATUS VERSION).
     * @return UNICARD_FW_UC3_REV2_MINOR pro uc3 v0.37, jinak UNICARD_FW_UC3_MINOR
     */
    extern unsigned unicard_get_uc3_minor ( void );

    /**
     * @brief Nastaví verzi firmware uc3 (26 nebo 37, jiná hodnota = 26).
     *
     * Jako unicard_set_fw(): při aktivním Connect se karta odpojí a znovu
     * připojí (dispatch příkazů závisí na verzi). v0.37 jen na MZ-800.
     */
    extern void unicard_set_uc3_version ( unsigned minor );

    /**
     * @brief Text verze firmware uc3 pro REV a STATUS VERSION.
     *
     * v0.26: "mz800emu v0.26" (klient pozná emulátor, jako uc1). v0.37: jako
     * firmware mk3b 0.37 pro MZ-800 ("%s v%d.%d", app_version.text = "MZ800").
     *
     * @param[out] buf Cíl (C řetězec).
     * @param size Velikost buf.
     */
    extern void unicard_get_uc3_version_text ( char *buf, size_t size );

    /* Čekací stavy karty uc3 (T na jeden přístup na port 50h/51h): karta drží Z80 ve WAIT, dokud přístup
     * neobslouží. Rychlou cestu obslouží firmware v přerušení sběrnice (zápis STSR a GDGSYNC na 50h, RKEY,
     * čtení dat otevřeného souboru bez převodu SharpASCII), ostatní čeká na jeho hlavní smyčku (čtení stavu,
     * příkazy, zápis dat, výstup příkazů, adresář, GETCONFIG); stejně od fw 0.26 (src/interrupt.c iowrEMU,
     * emu_MZFREPO_read_interrupt), RKEY od 0.37. Změřeno 2026-11-24 na Unicard mk3b (F429) a MZ-800 PAL programem
     * IOWAIT Unicard Manageru 3.0 (src/test/iowait.asm: 65 536 přístupů hned za sebou proti neobsazenému portu,
     * čítač 8253 z HSYNC): v0.26 podle fw 0.23 (oficiální firmware dlouhá léta), v0.37 podle fw 0.38b1. Hlavní
     * smyčka je průměr při kartě v klidu; čtení stránky souboru ze SD a delší práce příkazů (OPEN, MOUNT...)
     * se nepočítá. Čtení souboru v0.37 modulem busload (INIR 27,2 T na bajt proti 23,2 T), v0.26 nezměřené:
     * odhad o 1 T méně (rozdíl zápisu STSR 2,1 a 3,0 T). */
#define UNICARD_UC3_026_WAIT_STATUS_READ 21     /* 20,5 T */
#define UNICARD_UC3_026_WAIT_DATA_READ 22       /* 21,9 T */
#define UNICARD_UC3_026_WAIT_FILE_READ 3        /* odhad */
#define UNICARD_UC3_026_WAIT_WRITE_FAST 2       /* 2,1 T */
#define UNICARD_UC3_026_WAIT_WRITE 19           /* 18,7 T */
#define UNICARD_UC3_037_WAIT_STATUS_READ 28     /* 28,0 T */
#define UNICARD_UC3_037_WAIT_DATA_READ 33       /* 33,1 T */
#define UNICARD_UC3_037_WAIT_FILE_READ 4        /* 4,0 T (busload) */
#define UNICARD_UC3_037_WAIT_WRITE_FAST 3       /* 3,0 T */
#define UNICARD_UC3_037_WAIT_WRITE 23           /* 22,9 T */

    /* Nejdelší složka cesty (znaků), kterou karta přijme: FatFS firmwaru mk3b s FF_MAX_LFN 32. */
#define UNICARD_UC3_MAX_LFN 32

    /**
     * @brief Přijme karta cestu od klienta? (uc3: žádná složka delší než UNICARD_UC3_MAX_LFN)
     *
     * FatFS (create_name) delší složku odmítne u každé operace s cestou
     * (otevření, vytvoření, adresář, přejmenování...) chybou FR_INVALID_NAME.
     * Délka se počítá ve znacích kódové stránky karty (CP852: 1 bajt = 1 znak).
     * uc1 se nekontroluje.
     *
     * @param card_path cesta od klienta (kódová stránka karty)
     * @return FR_OK, nebo FR_INVALID_NAME
     */
    extern FRESULT unicard_path_name_check ( const char *card_path );

    /**
     * @brief uc3: konfigurace mechaniky /unicard/fdN.cfg podle FDC před jejím čtením.
     *
     * Konfiguraci zapisuje MOUNT jako karta. Přepíše se jen, když spravovaná
     * mechanika FDC drží jiný obraz (vložený z GUI emulátoru): obraz na SD jako
     * cesta karty bez konce řádku (jako MOUNT), mimo SD jako "***mz800emu path***".
     * Bez spravovaného FDC, s prázdnou mechanikou (karta po MOUNT chybějícího
     * obrazu), se stejným obrazem nebo se SD jen pro čtení se nemění.
     *
     * @param drive_id mechanika 0-3
     * @param cfg_full hostitelská cesta konfigurace
     */
    extern void unicard_fdcfg_sync_uc3 ( int drive_id, const char *cfg_full );

    /**
     * @brief Hodiny karty z NTP zapnuté? (platný TIMEZONE v /unicard/network.cfg)
     *
     * INFO 95h bajt 3 příznak 10h (jako MZPico). Řetězec POSIX TZ se kontroluje
     * jako ve firmware mk3b 0.37.
     *
     * @return 1 ano, 0 ne (bez TIMEZONE nebo chybný řetězec)
     */
    extern int unicard_ntp_enabled ( void );

    /**
     * @brief Nastaví datum hodin karty (čas běží dál).
     *
     * Rozsah jako RTC STM32 karty: roky 2000-2099.
     *
     * @return 0, nebo -1 pro neplatné datum (hodiny se nezmění)
     */
    extern int unicard_set_rtc_date ( uint8_t day, uint8_t month, uint16_t year );

    /**
     * @brief Nastaví čas hodin karty (datum zůstane).
     *
     * @return 0, nebo -1 pro neplatný čas (hodiny se nezmění)
     */
    extern int unicard_set_rtc_time ( uint8_t hour, uint8_t min, uint8_t sec );

    /** @brief Hodiny karty zase podle hostitele (rtc_offset = 0). */
    extern void unicard_rtc_reset ( void );

    extern FRESULT unicard_chdir ( char *dirpath );
    extern int unicard_get_cwd ( FRESULT *ff_res, char *buff, int buff_size );

    extern void unicard_dir_init ( st_UNICARD_DIR *dir );
    extern FRESULT unicard_dir_open ( st_UNICARD_DIR *dir, char *dirpath );
    extern FRESULT unicard_dir_close ( st_UNICARD_DIR *dir );
    extern FRESULT unicard_dir_read_filelist ( st_UNICARD_DIR *dir, char *buff, int buff_size );

    /**
     * Načtení další položky adresáře jako binární FILINFO.
     *
     * Položky "." a ".." jsou vynechány (g_dir_read_name je sám ignoruje).
     * Soubory s LFN délkou >= _MAX_LFN se přeskočí (cyklus uvnitř funkce).
     *
     * @param[out] finfo    naplněno pokud *eof == 0
     * @param[out] eof      1 pokud žádná další položka, 0 jinak
     * @retval FR_OK
     * @retval FR_DISK_ERR  dir není otevřený nebo g_stat selhal
     */
    extern FRESULT unicard_dir_read_filinfo ( st_UNICARD_DIR *dir, st_UNICARD_FILINFO *finfo, int *eof );
    extern int unicard_dir_is_open ( st_UNICARD_DIR *dir );

    extern void unicard_file_init ( st_UNICARD_FILE *file );
    extern FRESULT unicard_file_open ( st_UNICARD_FILE *file, char *filepath, uint8_t fa_mode );
    extern FRESULT unicard_file_close ( st_UNICARD_FILE *file );
    extern FRESULT unicard_file_read ( st_UNICARD_FILE *file, uint8_t *buff, uint32_t buff_size, uint32_t *read_len );

    /**
     * Zápis dat do otevřeného souboru.
     *
     * @param[out] write_len    skutečně zapsaný počet bytů
     * @retval FR_OK            úspěch (i částečný zápis vrací FR_OK; volající
     *                          ověří write_len == buff_size pro úplnost)
     * @retval FR_INVALID_PARAMETER soubor není otevřený
     * @retval FR_DISK_ERR      fwrite chyba
     */
    extern FRESULT unicard_file_write ( st_UNICARD_FILE *file, const uint8_t *buff, uint32_t buff_size, uint32_t *write_len );

    /**
     * Sync otevřeného souboru (flush + OS-level sync).
     */
    extern FRESULT unicard_file_sync ( st_UNICARD_FILE *file );

    /**
     * Zkrácení otevřeného souboru na aktuální pozici (ftell).
     * Implementováno přes _chsize_s (Windows) nebo ftruncate (POSIX).
     */
    extern FRESULT unicard_file_truncate ( st_UNICARD_FILE *file );
    extern int unicard_file_is_open ( st_UNICARD_FILE *file );
    extern int unicard_file_is_eof ( st_UNICARD_FILE *file );

    /**
     * Aktuální pozice ukazatele v otevřeném souboru.
     * Vrací 0 pokud soubor není otevřený (file->fh == NULL) nebo ftell selže.
     */
    extern uint32_t unicard_file_tell ( st_UNICARD_FILE *file );

    /**
     * Změna pozice ukazatele v otevřeném souboru.
     *
     * Módy (kompatibilní s firmware do_cmdSEEK):
     *   0 (SET):      offset přímo - fseek(fh, offset, SEEK_SET)
     *   1 (END):      f_size(file) - offset (offset = vzdálenost OD KONCE)
     *   2 (REL_UP):   tell(fh) + offset
     *   3 (REL_DOWN): tell(fh) - offset
     *
     * @retval FR_OK              úspěch
     * @retval FR_INVALID_PARAMETER neplatný mode nebo zavřený soubor
     * @retval FR_DISK_ERR        fseek/ftell selhalo
     */
    extern FRESULT unicard_file_seek ( st_UNICARD_FILE *file, uint8_t mode, uint32_t offset );

    /**
     * Velikost otevřeného souboru v bytech. Implementováno přes
     * fseek SEEK_END + ftell + fseek zpět. Vrací 0 pokud soubor není
     * otevřený.
     */
    extern uint32_t unicard_file_size ( st_UNICARD_FILE *file );

    /**
     * Naplnění st_UNICARD_FILINFO informacemi o cestě (soubor nebo
     * adresář). Cesta je relativně k SD root, prochází path canonicalizací.
     *
     * Mapování z hostitelského FS (POSIX g_stat):
     *   fsize:    statbuf.st_size
     *   fdate:    z localtime(statbuf.st_mtime), FAT format
     *   ftime:    dtto
     *   fattrib:  jen AM_DIR bit pokud je adresář (ostatní 0)
     *   fname:    basename truncated na 12 znaků (zjednodušení 8.3)
     *   lfname:   basename (full, max _MAX_LFN-1 znaků)
     *
     * @retval FR_OK         úspěch
     * @retval FR_NO_FILE    cesta neexistuje
     * @retval FR_DISK_ERR   g_stat selhal
     */
    extern FRESULT unicard_stat ( const char *path, st_UNICARD_FILINFO *finfo );

    /**
     * Informace o volném prostoru SD root volume.
     *
     * Reálná Unicard počítá v FAT clusterech/sektorech (1 sektor = 512 B).
     * Emulace převede výsledek statvfs / GetDiskFreeSpaceExW (cesta kořene
     * SD v UTF-8 převedená do UTF-16) na byty / 512 jako přibližný ekvivalent.
     *
     * @param[out] total_sect   celkový počet 512B "sektorů"
     * @param[out] free_sect    počet volných 512B "sektorů"
     * @retval FR_OK            úspěch
     * @retval FR_DISK_ERR      OS volání selhalo
     */
    extern FRESULT unicard_get_volume_info ( uint32_t *total_sect, uint32_t *free_sect );

    /**
     * Vytvoření adresáře v SD root.
     *
     * @retval FR_OK             úspěch
     * @retval FR_EXIST          adresář/soubor s tímto jménem už existuje
     * @retval FR_DISK_ERR       g_mkdir selhal
     */
    extern FRESULT unicard_mkdir ( const char *path );

    /**
     * Smazání souboru nebo prázdného adresáře.
     *
     * Pro neprázdný adresář volání selže (g_remove vrací non-zero, mapování
     * na FR_DENIED). Pokud cesta neexistuje, vrací FR_NO_FILE.
     *
     * @retval FR_OK
     * @retval FR_NO_FILE        cesta neexistuje
     * @retval FR_DENIED         nelze smazat (např. neprázdný dir)
     */
    extern FRESULT unicard_unlink ( const char *path );

    /**
     * Přejmenování / přesun souboru nebo adresáře v SD root.
     *
     * Cross-FS přesun by selhal s FR_DENIED, ale v praxi jsou oba paths
     * pod SD root (stejné FS), takže g_rename vždy uspěje pokud target
     * neexistuje.
     *
     * @retval FR_OK
     * @retval FR_NO_FILE        zdroj neexistuje
     * @retval FR_EXIST          cíl už existuje
     * @retval FR_DENIED         g_rename selhal z jiného důvodu
     */
    extern FRESULT unicard_rename ( const char *old_path, const char *new_path );

    /**
     * Nastavení časové značky souboru/adresáře.
     *
     * Vstupní 6 bytů odpovídá UNIMGR cmdUTIME formátu:
     *   fat_dt[0]: D (1..31)
     *   fat_dt[1]: M (1..12)
     *   fat_dt[2]: Y - 1980 (0..127)
     *   fat_dt[3]: H (0..23)
     *   fat_dt[4]: M (0..59)
     *   fat_dt[5]: S (0..59)
     *
     * Datum a čas se berou jako místní čas hostitele (mktime() s posunem
     * letního času platným v den souboru). Nastaví čas posledního přístupu
     * i změny; čas vytvoření (Windows) se nemění. Implementováno přes
     * utime() (POSIX) / SetFileTime() v UTC s cestou převedenou z UTF-8
     * do UTF-16 (Windows; ne _wutime(), ta v msvcrt.dll posouvá čas
     * o hodinu, když den souboru a dnešek leží v jiném období letního
     * času). FAT sekundová granularita 2s je převedena na POSIX 1s (ztráta
     * precision je tolerovatelná).
     *
     * @retval FR_OK             úspěch
     * @retval FR_NO_FILE        cesta neexistuje
     * @retval FR_INVALID_PARAMETER neplatná hodnota datumu/času
     * @retval FR_DISK_ERR       zápis času selhal (utime / SetFileTime)
     */
    extern FRESULT unicard_utime ( const char *path, const uint8_t fat_dt[6] );

    /**
     * No-op stub pro chmod (FAT atribut bity nelze 1:1 mapovat na POSIX
     * mode). Validuje vstup a vrací FR_OK pokud cesta existuje.
     *
     * Důvod: hostitelský FS nedokáže zachovat AM_RDO/AM_HID/AM_SYS/AM_ARC
     * mezi spuštěními bez shadow metadata souboru. Pro hlavní use case
     * (CP/M na FAT) je akceptovatelné. Pokud bude potřeba, lze v budoucnu
     * přepnout na shadow file v adresáři SD root.
     *
     * @retval FR_OK             úspěch (i když atributy nebyly změněny)
     * @retval FR_NO_FILE        cesta neexistuje
     */
    extern FRESULT unicard_chmod ( const char *path, uint8_t attr, uint8_t mask );

    /**
     * @brief Vloží nebo vysune obraz diskety na příkaz emulovaného správce Unicard.
     *
     * Míří na řadič spravovaný Unicard API (bez něj nedělá nic). Cesta se
     * převádí vůči kořeni SD karty; cesta mimo kořen nebo neexistující soubor
     * mechaniku nezmění (záznam na stderr). Do historie naposledy vložených
     * médií se nezapisuje. Platí pravidla sdíleného obrazu (fdc.h).
     *
     * Výměnu obrazu provede pod device_state_lock(): uvolňuje paměť mechaniky
     * (jméno, identita souboru), kterou UI čte pod týmž zámkem. Zámek si vezme
     * sama, pokud ho volající vlákno ještě nedrží (device_state_lock_held()).
     *
     * @param drive_id Mechanika (0..3).
     * @param filepath Cesta na SD kartě (UTF-8); "" = vysunout.
     * @pre Emu vlákno. UI vlákno pod zámkem na emu vlákno nečeká
     *      (device_request.h), takže čekání na zámek skončí.
     */
    extern void unicard_fdc_mount ( uint8_t drive_id, char *filepath );

    /**
     * @brief Zapíše nebo smaže konfiguraci jednotky jako firmware mk3b
     *        (cmdMOUNT): {SD}/unicard/fd0..fd3.cfg, ramdisc.cfg, qd.cfg,
     *        emm.cfg, sasi.cfg.
     *
     * @param dev_id jednotka 0-7
     * @param card_path cesta k obrazu tak, jak přišla portem (kódová stránka
     *        karty); prázdná = smazat konfiguraci
     * @return FR_OK; FR_NO_FILE když mazaná konfigurace neexistuje;
     *         FR_INVALID_PARAMETER pro dev_id > 7; FR_WRITE_PROTECTED (R/O
     *         SD); FR_DISK_ERR
     */
    extern FRESULT unicard_mount_cfg_set ( uint8_t dev_id, const char *card_path );

    /**
     * @brief Cesta z konfigurace jednotky (to, z čeho ji karta načetla).
     *
     * @param dev_id jednotka 0-7
     * @param out výstup (NUL-terminovaný, bez konce řádku, kódová stránka
     *        karty); prázdný když konfigurace není
     * @param size velikost výstupu
     * @return délka, nebo -1 když konfigurace není
     */
    extern int unicard_mount_cfg_get ( uint8_t dev_id, char *out, size_t size );

    /**
     * @brief Existuje obraz jednotky? Cestu bere jako firmware při načtení
     *        konfigurace: relativní je od kořene SD, ne od CWD.
     *
     * @param card_path cesta v kódové stránce karty
     * @return 1 když je to existující soubor, jinak 0
     */
    extern int unicard_mount_image_exists ( const char *card_path );

    /**
     * @brief Začne kopii souboru na pozadí (COPY 9Ah, UC API rev 2); cíl přepíše.
     *
     * Kopie pak běží po kusech přes unicard_copy_step() (repozitář ho volá při
     * čtení stavu) a dá se zrušit unicard_copy_cancel(). Běží nejvýš jedna.
     *
     * @param src_path zdroj (kódová stránka karty)
     * @param dst_path cíl (kódová stránka karty)
     * @return FR_OK kopie běží; FR_NO_FILE zdroj není soubor; FR_NO_PATH cílový
     *         adresář není; FR_DENIED cíl je adresář nebo totéž co zdroj;
     *         FR_WRITE_PROTECTED (R/O SD); FR_DISK_ERR
     */
    extern FRESULT unicard_copy_start ( const char *src_path, const char *dst_path );

    /**
     * @brief Další kus kopie (nejvýš max bajtů).
     *
     * @return 1 kopie běží dál; 0 kopie skončila, *res = výsledek (při chybě je
     *         nedokončený cíl smazaný)
     */
    extern int unicard_copy_step ( size_t max, FRESULT *res );

    /** @brief Zruší běžící kopii a smaže nedokončený cíl. */
    extern void unicard_copy_cancel ( void );

    /** @brief Běží kopie na pozadí? */
    extern int unicard_copy_active ( void );

    /** @brief Průběh kopie v procentech (0-99). */
    extern uint8_t unicard_copy_percent ( void );

    /**
     * @brief Svazek cloud: (UC API rev 2, jako MZPico a firmware mk3b 0.31).
     *
     * Emulátor místo api.mzpico.com čte složku hostitele: proměnná prostředí
     * MZ800EMU_UNICARD_CLOUD (přednost), jinak INI [UNICARD] cloud_dir (relativně
     * od složky konfigurace). Bez nich karta server nemá (jako bez sítě).
     * "cloud:/a/b" = <složka>/a/b.
     *
     * @return složka cloudu, nebo NULL
     */
    extern const char* unicard_cloud_root ( void );

    /**
     * @brief Je cloud dostupný? Se složkou cloudu: složka existuje. Bez ní: cloud přes síť zapnutý
     *        (unicard_cloud_net()). Jinak emulace hlásí, že není síť.
     */
    extern int unicard_cloud_online ( void );

    /**
     * @brief Bere se cloud ze skutečného serveru (unicard_cloud.c), jako na kartě?
     *
     * Jen bez složky cloudu (ta má přednost: testy). Volba INI [UNICARD] cloud_net (výchozí 1),
     * proměnná MZ800EMU_UNICARD_CLOUD_NET (0/1) má přednost. Server: CLOUDHOST v /unicard/network.cfg,
     * prázdné = api.mzpico.com.
     */
    extern int unicard_cloud_net ( void );

    /**
     * @brief Soubor vzdálených kláves (RKEY): proměnná MZ800EMU_UNICARD_RKEY, jinak INI rkey_file.
     *
     * Na kartě klávesy posílá shell (KEY přes síť); emulace je čte ze souboru
     * hostitele (kódy kláves manažeru) a soubor po přečtení smaže.
     *
     * @return cesta, nebo NULL
     */
    extern const char* unicard_rkey_file ( void );

    /** @brief Nastaví INI cloud_dir (prázdné nebo NULL = bez cloudu). */
    extern void unicard_set_cloud_dir ( const char *path );

    /** @brief Nastaví INI rkey_file (prázdné nebo NULL = bez vzdálených kláves). */
    extern void unicard_set_rkey_file ( const char *path );

    /**
     * @brief Relay NET z INI [UNICARD] net_relay (host[:port], JSON řádky přes TCP, jako fork MZPico),
     * proměnná prostředí MZ800EMU_UNICARD_NET_RELAY má přednost. Prázdné = podle network.cfg na SD jako karta.
     */
    extern const char* unicard_net_relay ( void );

    /** @brief Nastaví INI net_relay (prázdné nebo NULL = podle network.cfg). */
    extern void unicard_set_net_relay ( const char *relay );

    /** @brief Začíná cesta "cloud:"? */
    extern int unicard_cloud_is_path ( const char *path );

    /**
     * @brief Svazek ftp: (klient FTP firmwaru mk3b 0.38, UC-UniMgr docs/api.md 4.10): emulace bere místo serverů
     *        složku hostitele z MZ800EMU_UNICARD_FTP, každá její podsložka je jeden server ("ftp:/jmeno/cesta" =
     *        <složka>/jmeno/cesta).
     *
     * @return složka, nebo NULL
     */
    extern const char* unicard_ftp_root ( void );

    /**
     * @brief Je svazek ftp:? Se složkou MZ800EMU_UNICARD_FTP (testy) aspoň jeden server v ní, jinak jako karta
     *        server v /unicard/ftp.cfg emulované SD (skutečné servery FTP, unicard_ftp.c).
     */
    extern int unicard_ftp_online ( void );

    /** @brief Bere se místo serverů složka MZ800EMU_UNICARD_FTP? (jinak skutečné servery z ftp.cfg) */
    extern int unicard_ftp_folder ( void );

    /** @brief Začíná cesta "ftp:"? */
    extern int unicard_ftp_is_path ( const char *path );

    /** @brief Výpis jako text FILELIST; "ftp:/" jsou servery (podsložky). -1 = nevejde se, -2 = není. */
    extern int unicard_ftp_list ( const char *path, char *out, size_t max );

    /** @brief Stažení z ftp: do dst_path (cesta na kartě) na pozadí jako unicard_copy_start. */
    extern FRESULT unicard_ftp_copy_start ( const char *ftp_path, const char *dst_path );

    /** @brief Nahrání src_path (cesta na kartě) na ftp: na pozadí jako unicard_copy_start. */
    extern FRESULT unicard_ftp_put_start ( const char *src_path, const char *ftp_path );

    /** @brief MKD, DELE (adresář RMD), RNFR + RNTO na ftp: (jen na stejném serveru). FR_OK, jinak chyba. */
    extern FRESULT unicard_ftp_mkdir ( const char *path );
    extern FRESULT unicard_ftp_unlink ( const char *path );
    extern FRESULT unicard_ftp_rename ( const char *from, const char *to );

    /**
     * @brief Výpis složky cloudu jako text FILELIST ("jméno[/]" 0Dh "velikost"
     *        0Dh), složky napřed, abecedně. Neexistující složka = prázdný výpis
     *        (jako api.mzpico.com).
     *
     * @return délka textu, -1 = nevejde se do max
     */
    extern int unicard_cloud_list ( const char *path, char *out, size_t max );

    /**
     * @brief Stažení souboru z cloudu do dst_path (cesta na kartě) na pozadí,
     *        stejně jako unicard_copy_start (kroky unicard_copy_step).
     *
     * @return FR_OK běží; FR_NO_FILE soubor v cloudu není; jinak jako
     *         unicard_copy_start
     */
    extern FRESULT unicard_cloud_copy_start ( const char *cloud_path, const char *dst_path );

    /**
     * @brief Záznamy sekce konfigurace karty (GETCONFIG 92h, UC API rev 2).
     *
     * Sekce (velkými písmeny): NETWORK ({SD}/unicard/network.cfg), MZ, MZ800,
     * MZ700, MZ1500 ({SD}/unicard/unicard.cfg) a jen ke čtení STATUS (stav
     * sítě; emulace hlásí nastavené adresy a LINK 1).
     *
     * @param section sekce
     * @return pole záznamů po UNICARD_INI_REC_SIZE bajtech (klíč 16 + hodnota
     *         64), prázdné pro neznámou sekci nebo chybějící soubor;
     *         g_ptr_array_free(pole, TRUE)
     */
    extern GPtrArray* unicard_config_get ( const char *section );

    /**
     * @brief Nastaví klíč v konfiguraci karty (SETCONFIG 99h, UC API rev 2).
     *
     * @param section sekce (NETWORK, MZ, MZ800, MZ700, MZ1500)
     * @param key klíč (velkými písmeny)
     * @param value hodnota; prázdná klíč smaže
     * @return FR_OK; FR_INVALID_PARAMETER pro jinou sekci (i STATUS);
     *         FR_WRITE_PROTECTED (R/O SD); FR_DISK_ERR
     */
    extern FRESULT unicard_config_set ( const char *section, const char *key, const char *value );

    /* Největší soubor konfigurace karty (firmware 0.37: REPO_BUF_SIZE, vyrovnávací paměť souboru). */
#define UNICARD_CONFIG_FILE_MAX 4096

    /**
     * @brief Vejde se soubor konfigurace sekce do vyrovnávací paměti karty?
     *
     * Firmware 0.37 větší soubor než UNICARD_CONFIG_FILE_MAX odmítne
     * (GETCONFIG i SETCONFIG).
     *
     * @return FR_OK (i když soubor chybí, neznámá sekce nebo STATUS), FR_DENIED
     */
    extern FRESULT unicard_config_check_size ( const char *section );

    void unicard_ui_select_sd_root_directory(void);

    /**
     * @brief Změní SD root adresář; připojený Unicard se znovu připojí.
     *
     * Stejný adresář jako dosavadní root = nic. Připojený Unicard se
     * odpojí (zavře handly starého rootu), nastaví se nový root, a pokud
     * root nemá runtime `{SD}/unicard/`, vytvoří se; pak se Unicard znovu
     * připojí. Odpojený Unicard jen převezme nový root pro příští Connect.
     *
     * @param dirpath Nový root (zkopíruje se; NULL nebo "" = nic).
     * @pre Emu vlákno (zásah device_request): odpojení zavírá soubory,
     *      se kterými pracuje emulovaný Unicard.
     */
    void unicard_apply_sd_root ( const char *dirpath );

    /**
     * Bezpečné vyhodnocení emu-supplied cesty proti SD root jailu.
     *
     * Vstupní cesta z emulovaného Z80 programu se normalizuje (sloučení
     * "..", ".", "//" segmentů, konverze backslash na forward slash) a
     * vyhodnotí proti SD root adresáři. Pokud by normalizovaná cesta
     * vedla mimo SD root (tj. emu poslal víc ".." segmentů než kolik
     * jich může absorbovat zanoření work_dir), funkce zaloguje g_warning
     * s detaily pokusu a vrátí NULL.
     *
     * Implementace:
     *   1. Doplnění work_dir pokud emu_path nezačíná '/'
     *   2. Detekce escape: počet ".." segmentů > počet skutečných úrovní
     *   3. Build absolutní cesty SD_root + normalized
     *
     * @param emu_path  Cesta z emulovaného programu (relativní nebo
     *                  začínající '/' = SD-rooted, NE absolutní v
     *                  hostitelském FS). NULL nebo prázdný řetězec
     *                  ekvivalent SD rootu.
     * @return  Nově alokovaná absolutní cesta v rámci SD root, nebo
     *          NULL pokud cesta opouští jail. Volající vlastní výsledek
     *          a musí ho uvolnit přes baseui_tools_mem_free().
     */
    extern char* unicard_jail_resolve ( const char *emu_path );

    /**
     * Vyhodnocení emu-supplied cesty proti jailu s vrácením i naked
     * (= relativní k SD root) podoby cesty.
     *
     * Stejné chování jako unicard_jail_resolve, ale navíc vrací
     * normalizovanou relativní podobu (vede vždy zpod '/' = SD root).
     * Některá call sites tu potřebují pro uložení do struktur
     * (st_UNICARD_FILE.filepath, st_UNICARD_DIR.dirpath, work_dir).
     *
     * @param emu_path     Vstupní cesta z emulovaného programu.
     * @param[out] naked   Naplněno naked cestou pokud return != NULL.
     *                     Caller vlastní (baseui_tools_mem_free).
     * @return  Absolutní cesta v SD root nebo NULL při escape. Při
     *          NULL je *naked taky NULL.
     */
    extern char* unicard_jail_resolve_with_naked ( const char *emu_path, char **naked );

    /**
     * Test "soft" jail bez logování (pro speciální call sites, např.
     * dir_read kde sestavujeme cestu z DIR struct a chceme jen
     * abort flag).
     *
     * @return  TRUE pokud kombinovaná cesta zůstává uvnitř SD root.
     */
    extern int unicard_jail_check_inside ( const char *naked_path );

    /* ------------------------------------------------------------------
     * R/O režim emulované SD karty
     *
     * Při aktivním read-only se blokují všechny modifikační operace
     * Unicard API (file write, truncate, mkdir, unlink, rename, utime,
     * file_open s write/create flagy). Operace vrátí FR_WRITE_PROTECTED
     * a vystaví per-session warning na konzoli (první výskyt info,
     * další potlačené do restartu emulátoru).
     * ------------------------------------------------------------------ */

    /**
     * Nastavení R/O režimu emulované SD karty.
     *
     * Při zapnutí vystaví info zprávu do konzole. Vypnutí je tiché.
     * Změna stavu resetuje per-session counter potlačení warningů.
     */
    extern void unicard_set_readonly ( int readonly );

    /**
     * Test aktuálního R/O stavu.
     *
     * @return  TRUE pokud je SD karta v R/O režimu.
     */
    extern int unicard_test_readonly ( void );

    /**
     * Vystavení per-session warningu o zablokované modifikační operaci.
     *
     * První volání v session vypíše g_warning, další jsou potlačené.
     * Counter se resetuje při restart emulátoru (statická proměnná v
     * .data segmentu) nebo při změně readonly flagu.
     */
    extern void unicard_warn_readonly_blocked ( void );

#define UNICARD_TEST_IS_CONNECTED ( g_unicard.connected == UNICARD_CONNECTION_CONNECTED )

/** @brief Výchozí kořen SD karty, relativní vůči konfiguračnímu adresáři
 * (unicard_get_sd_root_dirpath()). Obsahuje příponu platformy - každá
 * platforma má vlastní adresář (dřív sdílené "SD" dávalo zmatečný obsah
 * při přepínání mezi MZ-700/800/1500). */
#define UNICARD_DEFAULT_SD_ROOT     "SD-" MZ_PLATFORM_SUFFIX
#define UNICARD_DEFAULT_DIR_MODE     0775

#define UNICARD_UNIMGR_DIR                  "unicard"
    // /unicard/fd0.cfg
#define UNICARD_FDCFG_FILE1                 "/unicard/fd"
#define UNICARD_FDCFG_FILE2                 ".cfg"

#define UNICARD_UNIMGR_MZFLOADER_MZQ        "mzfloader.mzq"
#define UNICARD_UNIMGR_MZFLOADER_CFG        "mzfloader.cfg"
#define UNICARD_UNIMGR_MGR_MZF              "mgr.mzf"
#define UNICARD_UNIMGR_MGR800_MZF           "mgr800.mzf"
#define UNICARD_UNIMGR_MGR1500_MZF          "mgr1500.mzf"
#define UNICARD_UNIMGR_MGR700_MZF           "mgr700.mzf"

#ifdef __cplusplus
}
#endif

#endif /* UNICARD_H */

