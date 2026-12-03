// STRATUM Clean-Room Native Win32 Multilingual Installer (C++20, Zero External Libraries, Zero Admin Required)
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0A00
#endif
#ifndef UNICODE
#define UNICODE
#endif
#ifndef _UNICODE
#define _UNICODE
#endif
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX

#include "../core/version.h"

#include <windows.h>
#include <commctrl.h>
#include <dwmapi.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <shellapi.h>
#include <bcrypt.h>

#include <algorithm>
#include <cstdio>
#include <cstdint>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

#define IDI_SETUP_ICON       101
#define IDR_STRATUM_PAYLOAD  201

// Welcome Step Controls
#define IDC_LBL_WEL_HEAD     1101
#define IDC_LBL_WEL_BODY     1102
#define IDC_LBL_WEL_PICK     1103
#define IDC_BTN_LANG_BASE    1110 // 1110..1117 (8 languages)
#define IDC_BTN_NEXT         1120

// Install Step Controls
#define IDC_LBL_INST_DIR     1201
#define IDC_EDIT_INSTALL     1202
#define IDC_BTN_BROWSE_INST  1203
#define IDC_LBL_DATA_DIR     1204
#define IDC_EDIT_DATA        1205
#define IDC_BTN_BROWSE_DATA  1206
#define IDC_LBL_DATA_FREE    1207
#define IDC_CHK_DESKTOP      1208
#define IDC_CHK_STARTMENU    1209
#define IDC_CHK_LAUNCH       1210
#define IDC_LBL_WV2          1211
#define IDC_PROGRESS         1212
#define IDC_LBL_STATUS       1213
#define IDC_BTN_BACK         1214
#define IDC_BTN_CANCEL       1215
#define IDC_BTN_INSTALL      1216

// Shared Header
#define IDC_LBL_TITLE        1001
#define IDC_LBL_SUB          1002

#define WM_SETUP_PROGRESS    (WM_APP + 10)
#define WM_SETUP_DONE        (WM_APP + 11)

namespace {

constexpr COLORREF kColBg        = RGB(10, 15, 26);
constexpr COLORREF kColCard      = RGB(18, 26, 42);
constexpr COLORREF kColCardAct   = RGB(26, 36, 56);
constexpr COLORREF kColEditBg    = RGB(13, 20, 34);
constexpr COLORREF kColBorder    = RGB(52, 69, 98);
constexpr COLORREF kColGold      = RGB(214, 177, 106);
constexpr COLORREF kColGoldHi    = RGB(236, 209, 148);
constexpr COLORREF kColGoldDark  = RGB(14, 17, 24);
constexpr COLORREF kColText      = RGB(242, 247, 255);
constexpr COLORREF kColMuted     = RGB(182, 198, 220);
constexpr COLORREF kColCyan      = RGB(56, 219, 248);
constexpr COLORREF kColOk        = RGB(74, 222, 168);
constexpr COLORREF kColWarn      = RGB(251, 191, 36);

struct SetupLocale {
    const char*    code;        // Saved into stratum.settings.json ("en", "ru", "de", "pl", "fr", "es", "zh-CN", "ja")
    const wchar_t* langLabel;   // Button text on Welcome page
    const wchar_t* titlePref;
    const wchar_t* sub;
    const wchar_t* welHead;
    const wchar_t* welBody;
    const wchar_t* welPick;
    const wchar_t* btnNext;
    const wchar_t* btnBack;
    const wchar_t* btnCancel;
    const wchar_t* btnClose;
    const wchar_t* btnBrowse;
    const wchar_t* btnInstall;
    const wchar_t* btnFinish;
    const wchar_t* lblInstDir;
    const wchar_t* lblDataDir;
    const wchar_t* freePref;
    const wchar_t* freeSafeguard;
    const wchar_t* freeFallback;
    const wchar_t* unitGb;
    const wchar_t* unitTb;
    const wchar_t* chkDesktop;
    const wchar_t* chkStart;
    const wchar_t* chkLaunch;
    const wchar_t* wv2Ok;
    const wchar_t* wv2Warn;
    const wchar_t* statusReady;
    const wchar_t* statusDone;
    const wchar_t* browseInstTitle;
    const wchar_t* browseDataTitle;
    const wchar_t* progCheck;
    const wchar_t* progDirs;
    const wchar_t* progPrep;
    const wchar_t* progExtract;
    const wchar_t* progConfig;
    const wchar_t* progShortcuts;
    const wchar_t* progDone;
};

const SetupLocale kLocales[8] = {
    { // 0: English
        "en", L"English (EN)",
        L"STRATUM SETUP v",
        L"Clean-room VFS mod manager — Steam, GOG & Epic game files stay untouched.",
        L"Welcome to STRATUM",
        L"This wizard installs STRATUM without admin privileges, zero background telemetry,\r\nand lets you place modpacks and downloads cache on any local NTFS drive.",
        L"Choose installation and interface language:",
        L"Next  →", L"←  Back", L"Cancel", L"Close", L"Browse...", L"Install STRATUM", L"Finish",
        L"1. Application folder (no admin rights required):",
        L"2. Folder for modpacks, profiles & downloads cache (largest NTFS drive selected):",
        L"Free on selected drive: ", L"  •  Profiles & saves are preserved on updates",
        L"Choose a local NTFS drive with enough free space (non-system drive recommended)",
        L"GB", L"TB",
        L"Create STRATUM shortcut on Desktop",
        L"Add STRATUM to Start Menu",
        L"Launch STRATUM right after installation",
        L"✓ Microsoft Edge WebView2 Runtime detected — interface ready",
        L"⚠ Microsoft Edge WebView2 Runtime not found — install it from Microsoft to run UI",
        L"Ready to install. Click \"Install STRATUM\" to begin.",
        L"✓ STRATUM installed! Click \"Finish\" to open the app.",
        L"Choose folder to install STRATUM application",
        L"Choose folder for modpacks, profiles and downloads cache",
        L"Verifying embedded STRATUM package...",
        L"Creating application and storage folders...",
        L"Preparing STRATUM files...",
        L"Extracting StratumUI, VFS kernel and 8 locales...",
        L"Saving language & storage paths (preserving existing profiles)...",
        L"Creating STRATUM shortcuts...",
        L"✓ STRATUM installation completed!"
    },
    { // 1: Russian
        "ru", L"Русский (RU)",
        L"УСТАНОВКА STRATUM v",
        L"Менеджер модов на своём VFS-ядре — файлы игр в Steam, GOG и Epic остаются чистыми.",
        L"Добро пожаловать в STRATUM",
        L"Мастер установит STRATUM без прав администратора и без фоновой телеметрии,\r\nа сборки и кэш загрузок можно сразу вынести на любой свободный NTFS-диск.",
        L"Выбери язык установки и интерфейса:",
        L"Далее  →", L"←  Назад", L"Отмена", L"Закрыть", L"Обзор...", L"Установить STRATUM", L"Готово",
        L"1. Папка программы (не требует прав администратора):",
        L"2. Папка для сборок, модов и кэша загрузок (выбран самый свободный диск):",
        L"Свободно на выбранном диске: ", L"  •  Сборки и сейвы защищены при обновлениях",
        L"Укажи локальный NTFS-диск со свободным местом (рекомендуется не диск C:)",
        L"ГБ", L"ТБ",
        L"Создать ярлык STRATUM на Рабочем столе",
        L"Добавить STRATUM в меню «Пуск»",
        L"Запустить STRATUM сразу после установки",
        L"✓ Microsoft Edge WebView2 Runtime установлен — интерфейс готов к запуску",
        L"⚠ Microsoft Edge WebView2 Runtime не найден — установите его с сайта Microsoft",
        L"Готово к установке. Нажми «Установить STRATUM».",
        L"✓ STRATUM установлен! Нажми «Готово», чтобы открыть лаунчер.",
        L"Выбери папку для установки программы STRATUM",
        L"Выбери папку для хранения сборок, модов и загрузок",
        L"Проверка встроенного пакета STRATUM...",
        L"Создание папок программы и хранилища сборок...",
        L"Подготовка файлов STRATUM...",
        L"Распаковка StratumUI, VFS-ядра и 8 локализаций...",
        L"Сохранение языка и путей хранилища (без перезаписи профилей)...",
        L"Создание ярлыков STRATUM...",
        L"✓ Установка STRATUM успешно завершена!"
    },
    { // 2: German
        "de", L"Deutsch (DE)",
        L"STRATUM SETUP v",
        L"Nativer VFS-Mod-Manager — Steam-, GOG- & Epic-Spieldateien bleiben unberührt.",
        L"Willkommen bei STRATUM",
        L"Dieser Assistent installiert STRATUM ohne Admin-Rechte und ohne Telemetrie.\r\nModpacks und Download-Cache lassen sich auf jedes lokale NTFS-Laufwerk legen.",
        L"Sprache für Installation und Oberfläche wählen:",
        L"Weiter  →", L"←  Zurück", L"Abbrechen", L"Schließen", L"Ordner...", L"STRATUM installieren", L"Fertig",
        L"1. Programmordner (keine Admin-Rechte erforderlich):",
        L"2. Ordner für Modpacks, Profile & Download-Cache (größtes NTFS-Laufwerk):",
        L"Frei auf gewähltem Laufwerk: ", L"  •  Profile & Spielstände bleiben bei Updates erhalten",
        L"Wähle ein lokales NTFS-Laufwerk mit genügend freiem Speicherplatz",
        L"GB", L"TB",
        L"STRATUM-Verknüpfung auf dem Desktop erstellen",
        L"STRATUM zum Startmenü hinzufügen",
        L"STRATUM direkt nach der Installation starten",
        L"✓ Microsoft Edge WebView2 Runtime gefunden — Oberfläche bereit",
        L"⚠ Microsoft Edge WebView2 Runtime nicht gefunden — bitte von Microsoft installieren",
        L"Bereit zur Installation. Klicke auf „STRATUM installieren“.",
        L"✓ STRATUM installiert! Klicke auf „Fertig“, um die App zu starten.",
        L"Installationsordner für STRATUM wählen",
        L"Speicherordner für Modpacks, Profile und Downloads wählen",
        L"Prüfe eingebettetes STRATUM-Paket...",
        L"Erstelle Programm- und Speicherordner...",
        L"Bereite STRATUM-Dateien vor...",
        L"Entpacke StratumUI, VFS-Kern und 8 Sprachen...",
        L"Speichere Sprache & Pfade (bestehende Profile bleiben erhalten)...",
        L"Erstelle STRATUM-Verknüpfungen...",
        L"✓ STRATUM-Installation abgeschlossen!"
    },
    { // 3: Polish
        "pl", L"Polski (PL)",
        L"INSTALATOR STRATUM v",
        L"Natywny menedżer modów VFS — pliki gier Steam, GOG i Epic pozostają czyste.",
        L"Witamy w STRATUM",
        L"Kreator zainstaluje STRATUM bez uprawnień administratora i bez telemetrii.\r\nPaczki modów i pamięć pobrań możesz umieścić na dowolnym dysku NTFS.",
        L"Wybierz język instalacji i interfejsu:",
        L"Dalej  →", L"←  Wstecz", L"Anuluj", L"Zamknij", L"Przeglądaj...", L"Zainstaluj STRATUM", L"Zakończ",
        L"1. Folder aplikacji (nie wymaga uprawnień administratora):",
        L"2. Folder na paczki modów, profile i cache pobrań (wybrano największy dysk):",
        L"Wolne miejsce na dysku: ", L"  •  Profile i zapisy są chronione przy aktualizacjach",
        L"Wybierz lokalny dysk NTFS z wystarczającą ilością wolnego miejsca",
        L"GB", L"TB",
        L"Utwórz skrót STRATUM na Pulpicie",
        L"Dodaj STRATUM do menu Start",
        L"Uruchom STRATUM od razu po instalacji",
        L"✓ Microsoft Edge WebView2 Runtime jest zainstalowany — interfejs gotowy",
        L"⚠ Brak Microsoft Edge WebView2 Runtime — zainstaluj ze strony Microsoft",
        L"Gotowe do instalacji. Kliknij „Zainstaluj STRATUM”.",
        L"✓ Zainstalowano STRATUM! Kliknij „Zakończ”, aby uruchomić.",
        L"Wybierz folder instalacji aplikacji STRATUM",
        L"Wybierz folder na paczki modów, profile i pobrane pliki",
        L"Sprawdzanie wbudowanego pakietu STRATUM...",
        L"Tworzenie folderów programu i danych...",
        L"Przygotowywanie plików STRATUM...",
        L"Wypakowywanie StratumUI, jądra VFS i 8 języków...",
        L"Zapisywanie języka i ścieżek (istniejące profile pozostają nietknięte)...",
        L"Tworzenie skrótów STRATUM...",
        L"✓ Instalacja STRATUM zakończona pomyślnie!"
    },
    { // 4: French
        "fr", L"Français (FR)",
        L"INSTALLATION STRATUM v",
        L"Gestionnaire de mods VFS natif — vos dossiers Steam, GOG et Epic restent intacts.",
        L"Bienvenue dans STRATUM",
        L"Cet assistant installe STRATUM sans droits administrateur ni télémétrie.\r\nPlacez vos collections et le cache sur n’importe quel disque local NTFS.",
        L"Choisissez la langue d’installation et de l’interface :",
        L"Suivant  →", L"←  Retour", L"Annuler", L"Fermer", L"Parcourir...", L"Installer STRATUM", L"Terminer",
        L"1. Dossier de l’application (sans droits administrateur) :",
        L"2. Dossier des collections, profils et cache (disque NTFS le plus spacieux) :",
        L"Espace libre sur ce disque : ", L"  •  Profils et sauvegardes préservés lors des mises à jour",
        L"Choisissez un disque NTFS local avec suffisamment d’espace libre",
        L"Go", L"To",
        L"Créer un raccourci STRATUM sur le Bureau",
        L"Ajouter STRATUM au menu Démarrer",
        L"Lancer STRATUM immédiatement après l’installation",
        L"✓ Microsoft Edge WebView2 Runtime détecté — interface prête",
        L"⚠ Microsoft Edge WebView2 Runtime introuvable — installez-le depuis Microsoft",
        L"Prêt à installer. Cliquez sur « Installer STRATUM ».",
        L"✓ STRATUM est installé ! Cliquez sur « Terminer » pour ouvrir l’application.",
        L"Choisir le dossier d’installation de STRATUM",
        L"Choisir le dossier des collections, profils et téléchargements",
        L"Vérification du paquet STRATUM intégré...",
        L"Création des dossiers de l’application et du stockage...",
        L"Préparation des fichiers STRATUM...",
        L"Extraction de StratumUI, du noyau VFS et des 8 langues...",
        L"Enregistrement de la langue et des chemins (profils existants préservés)...",
        L"Création des raccourcis STRATUM...",
        L"✓ Installation de STRATUM terminée !"
    },
    { // 5: Spanish
        "es", L"Español (ES)",
        L"INSTALACIÓN DE STRATUM v",
        L"Gestor de mods VFS nativo — tus archivos de Steam, GOG y Epic quedan intactos.",
        L"Bienvenido a STRATUM",
        L"Este asistente instala STRATUM sin permisos de administrador y sin telemetría.\r\nPuedes guardar tus colecciones y caché en cualquier unidad NTFS local.",
        L"Elige el idioma de instalación y de la interfaz:",
        L"Siguiente  →", L"←  Atrás", L"Cancelar", L"Cerrar", L"Examinar...", L"Instalar STRATUM", L"Finalizar",
        L"1. Carpeta de la aplicación (no requiere administrador):",
        L"2. Carpeta para colecciones, perfiles y caché (unidad NTFS con más espacio):",
        L"Espacio libre en esta unidad: ", L"  •  Perfiles y partidas protegidos al actualizar",
        L"Elige una unidad NTFS local con espacio suficiente",
        L"GB", L"TB",
        L"Crear acceso directo de STRATUM en el Escritorio",
        L"Añadir STRATUM al menú Inicio",
        L"Iniciar STRATUM justo después de instalar",
        L"✓ Microsoft Edge WebView2 Runtime detectado — interfaz lista",
        L"⚠ No se encontró Microsoft Edge WebView2 Runtime — instálalo desde Microsoft",
        L"Listo para instalar. Pulsa «Instalar STRATUM».",
        L"✓ ¡STRATUM instalado! Pulsa «Finalizar» para abrir la aplicación.",
        L"Elige la carpeta para instalar STRATUM",
        L"Elige la carpeta para colecciones, perfiles y descargas",
        L"Verificando el paquete integrado de STRATUM...",
        L"Creando carpetas de programa y almacenamiento...",
        L"Preparando archivos de STRATUM...",
        L"Extrayendo StratumUI, núcleo VFS y 8 idiomas...",
        L"Guardando idioma y rutas (conservando perfiles existentes)...",
        L"Creando accesos directos de STRATUM...",
        L"✓ ¡Instalación de STRATUM completada!"
    },
    { // 6: Simplified Chinese
        "zh-CN", L"简体中文 (ZH)",
        L"STRATUM 安装程序 v",
        L"原生 VFS 模组管理器 — Steam、GOG 与 Epic 游戏目录保持完全纯净。",
        L"欢迎使用 STRATUM",
        L"本向导无需管理员权限，无任何后台遥测，\r\n可将合集与下载缓存直接存放在任意本地 NTFS 磁盘。",
        L"请选择安装与界面语言：",
        L"下一步  →", L"←  上一步", L"取消", L"关闭", L"浏览...", L"安装 STRATUM", L"完成",
        L"1. 程序安装目录（无需管理员权限）：",
        L"2. 合集、配置与下载缓存目录（已自动选择空间最大的本地盘）：",
        L"当前磁盘可用空间：", L"  •  更新时自动保留已有配置与存档",
        L"请选择有足够剩余空间的本地 NTFS 磁盘（建议非 C 盘）",
        L"GB", L"TB",
        L"在桌面创建 STRATUM 快捷方式",
        L"将 STRATUM 添加到开始菜单",
        L"安装完成后立即启动 STRATUM",
        L"✓ 已检测到 Microsoft Edge WebView2 运行时 — 界面就绪",
        L"⚠ 未检测到 Microsoft Edge WebView2 运行时 — 请前往微软官网安装",
        L"准备就绪，请点击“安装 STRATUM”。",
        L"✓ STRATUM 安装完成！点击“完成”即可启动。",
        L"选择 STRATUM 程序安装目录",
        L"选择合集、配置与下载缓存目录",
        L"正在校验内置 STRATUM 安装包...",
        L"正在创建程序与数据存储目录...",
        L"正在准备 STRATUM 文件...",
        L"正在解压 StratumUI、VFS 内核与 8 种语言包...",
        L"正在保存语言与目录配置（保留现有配置）...",
        L"正在创建 STRATUM 快捷方式...",
        L"✓ STRATUM 安装成功！"
    },
    { // 7: Japanese
        "ja", L"日本語 (JA)",
        L"STRATUM セットアップ v",
        L"ネイティブ VFS Modマネージャー — Steam/GOG/Epicのゲーム本体を汚しません。",
        L"STRATUM へようこそ",
        L"管理者権限なし・バックグラウンド収集ゼロでインストールできます。\r\nModパックとダウンロードキャッシュは任意のNTFSドライブに配置できます。",
        L"インストールとUIの言語を選択してください：",
        L"次へ  →", L"←  戻る", L"キャンセル", L"閉じる", L"参照...", L"STRATUM をインストール", L"完了",
        L"1. アプリのインストール先（管理者権限不要）：",
        L"2. Modパック・プロファイル・キャッシュ保存先（空き容量最大のNTFSドライブ）：",
        L"選択ドライブの空き容量：", L"  •  更新時もプロファイルとセーブを保護します",
        L"十分な空き容量があるローカルNTFSドライブを選択してください",
        L"GB", L"TB",
        L"デスクトップに STRATUM のショートカットを作成",
        L"スタートメニューに STRATUM を追加",
        L"インストール完了後に STRATUM を起動する",
        L"✓ Microsoft Edge WebView2 Runtime 検出済み — UI起動可能",
        L"⚠ Microsoft Edge WebView2 Runtime が見つかりません — Microsoftから導入してください",
        L"インストール準備完了。「STRATUM をインストール」をクリックしてください。",
        L"✓ STRATUM をインストールしました！「完了」で起動します。",
        L"STRATUM 本体のインストール先を選択",
        L"Modパック・プロファイル・ダウンロードの保存先を選択",
        L"内蔵 STRATUM パッケージを検証中...",
        L"アプリとデータ保存フォルダを作成中...",
        L"STRATUM ファイルを準備中...",
        L"StratumUI・VFSカーネル・8言語パックを展開中...",
        L"言語と保存パスを保存中（既存プロファイルは保持）...",
        L"STRATUM ショートカットを作成中...",
        L"✓ STRATUM のインストールが完了しました！"
    }
};

int DetectDefaultLangIdx() {
    LANGID primary = PRIMARYLANGID(GetUserDefaultUILanguage());
    switch (primary) {
    case LANG_RUSSIAN:  return 1;
    case LANG_GERMAN:   return 2;
    case LANG_POLISH:   return 3;
    case LANG_FRENCH:   return 4;
    case LANG_SPANISH:  return 5;
    case LANG_CHINESE:  return 6;
    case LANG_JAPANESE: return 7;
    default:            return 0;
    }
}

int g_langIdx = 0;
int g_step    = 0; // 0 = Welcome & Language, 1 = Paths & Install
bool g_chkDesktopVal = true;
bool g_chkStartVal   = true;
bool g_chkLaunchVal  = true;

const SetupLocale& CurLoc() { return kLocales[g_langIdx]; }

HBRUSH g_brBg     = nullptr;
HBRUSH g_brEdit   = nullptr;
HFONT  g_fTitle   = nullptr;
HFONT  g_fHead    = nullptr;
HFONT  g_fSub     = nullptr;
HFONT  g_fLabel   = nullptr;
HFONT  g_fBody    = nullptr;
HFONT  g_fMono    = nullptr;
HFONT  g_fBtn     = nullptr;

HWND g_hwnd          = nullptr;
HWND g_lblTitle      = nullptr;
HWND g_lblSub        = nullptr;

// Step 0 controls
HWND g_lblWelHead    = nullptr;
HWND g_lblWelBody    = nullptr;
HWND g_lblWelPick    = nullptr;
HWND g_btnLang[8]{};
HWND g_btnNext       = nullptr;

// Step 1 controls
HWND g_lblInstDir    = nullptr;
HWND g_edInstall     = nullptr;
HWND g_btnBrowseInst = nullptr;
HWND g_lblDataDir    = nullptr;
HWND g_edData        = nullptr;
HWND g_btnBrowseData = nullptr;
HWND g_lblDataFree   = nullptr;
HWND g_chkDesktop    = nullptr;
HWND g_chkStartMenu  = nullptr;
HWND g_chkLaunch     = nullptr;
HWND g_lblWv2        = nullptr;
HWND g_progress      = nullptr;
HWND g_lblStatus     = nullptr;
HWND g_btnBack       = nullptr;
HWND g_btnCancel     = nullptr;
HWND g_btnInstall    = nullptr;

bool g_installing    = false;
bool g_installedOk   = false;
std::wstring g_finalInstallDir;

std::string WideToUtf8(const std::wstring& w) {
    if (w.empty()) return {};
    int len = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    if (len <= 0) return {};
    std::string s(static_cast<size_t>(len), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.c_str(), static_cast<int>(w.size()), s.data(), len, nullptr, nullptr);
    return s;
}

std::wstring Utf8ToWide(const std::string& s) {
    if (s.empty()) return {};
    int len = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), static_cast<int>(s.size()), nullptr, 0);
    if (len <= 0) return {};
    std::wstring w(static_cast<size_t>(len), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), static_cast<int>(s.size()), w.data(), len);
    return w;
}

std::string JsonEscape(const std::string& in) {
    std::string out;
    out.reserve(in.size() + 16);
    for (char c : in) {
        if (c == '\\') out += "\\\\";
        else if (c == '"') out += "\\\"";
        else if (c == '\n') out += "\\n";
        else if (c == '\r') out += "\\r";
        else out.push_back(c);
    }
    return out;
}

std::wstring TrimBackslashes(std::wstring p) {
    while (p.size() > 3 && (p.back() == L'\\' || p.back() == L'/')) p.pop_back();
    return p;
}

bool EnsureDirsW(const std::wstring& dir) {
    if (dir.empty()) return false;
    DWORD attr = GetFileAttributesW(dir.c_str());
    if (attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_DIRECTORY)) return true;
    size_t pos = dir.find_last_of(L"\\/");
    if (pos != std::wstring::npos && pos > 2) EnsureDirsW(dir.substr(0, pos));
    return CreateDirectoryW(dir.c_str(), nullptr) || GetLastError() == ERROR_ALREADY_EXISTS;
}

uint64_t GetDriveFreeBytesW(const std::wstring& path) {
    if (path.size() < 2 || path[1] != L':') return 0;
    std::wstring root = path.substr(0, 2) + L"\\";
    ULARGE_INTEGER avail{}, total{}, freeB{};
    if (GetDiskFreeSpaceExW(root.c_str(), &avail, &total, &freeB)) return avail.QuadPart;
    return 0;
}

std::wstring FormatGbW(uint64_t bytes) {
    double gb = static_cast<double>(bytes) / (1024.0 * 1024.0 * 1024.0);
    wchar_t buf[64]{};
    if (gb >= 1000.0) std::swprintf(buf, 64, L"%.1f %ls", gb / 1024.0, CurLoc().unitTb);
    else std::swprintf(buf, 64, L"%.0f %ls", gb, CurLoc().unitGb);
    return buf;
}

std::wstring DefaultInstallDirW() {
    wchar_t buf[MAX_PATH]{};
    if (GetEnvironmentVariableW(L"LOCALAPPDATA", buf, MAX_PATH) > 0) {
        return std::wstring(buf) + L"\\STRATUM";
    }
    return L"C:\\STRATUM";
}

std::wstring RecommendedDataDirW() {
    wchar_t winDir[MAX_PATH]{};
    GetWindowsDirectoryW(winDir, MAX_PATH);
    wchar_t sysLetter = (winDir[0] >= L'a' && winDir[0] <= L'z') ? static_cast<wchar_t>(winDir[0] - L'a' + L'A') : winDir[0];

    DWORD mask = GetLogicalDrives();
    wchar_t bestNonSys = 0;
    uint64_t bestNonSysFree = 0;
    wchar_t bestAny = L'C';
    uint64_t bestAnyFree = 0;

    for (int i = 0; i < 26; ++i) {
        if (!(mask & (1u << i))) continue;
        wchar_t ch = static_cast<wchar_t>(L'A' + i);
        wchar_t drv[4] = { ch, L':', L'\\', L'\0' };
        if (GetDriveTypeW(drv) != DRIVE_FIXED) continue;
        wchar_t volName[128]{}, fsName[64]{};
        GetVolumeInformationW(drv, volName, 128, nullptr, nullptr, nullptr, fsName, 64);
        if (_wcsicmp(fsName, L"NTFS") != 0) continue;
        if (std::wstring(volName).find(L"Google") != std::wstring::npos) continue;
        ULARGE_INTEGER avail{}, total{}, freeB{};
        if (!GetDiskFreeSpaceExW(drv, &avail, &total, &freeB)) continue;
        if (avail.QuadPart > bestAnyFree) { bestAnyFree = avail.QuadPart; bestAny = ch; }
        if (ch != sysLetter && avail.QuadPart >= (30ULL * 1024 * 1024 * 1024) && avail.QuadPart > bestNonSysFree) {
            bestNonSysFree = avail.QuadPart;
            bestNonSys = ch;
        }
    }
    wchar_t chosen = bestNonSys ? bestNonSys : bestAny;
    return std::wstring(1, chosen) + L":\\STRATUM_Data";
}

bool IsWebView2Installed() {
    const wchar_t* keys[] = {
        L"SOFTWARE\\WOW6432Node\\Microsoft\\EdgeUpdate\\Clients\\{F3017226-FE2A-4295-8BDF-00C3A9A7E4C5}",
        L"SOFTWARE\\Microsoft\\EdgeUpdate\\Clients\\{F3017226-FE2A-4295-8BDF-00C3A9A7E4C5}"
    };
    HKEY roots[] = { HKEY_LOCAL_MACHINE, HKEY_CURRENT_USER };
    for (HKEY r : roots) {
        for (const wchar_t* k : keys) {
            HKEY hk = nullptr;
            if (RegOpenKeyExW(r, k, 0, KEY_READ, &hk) == ERROR_SUCCESS) {
                wchar_t pv[128]{};
                DWORD sz = sizeof(pv), type = 0;
                bool ok = (RegQueryValueExW(hk, L"pv", nullptr, &type, reinterpret_cast<LPBYTE>(pv), &sz) == ERROR_SUCCESS &&
                           pv[0] != L'\0' && wcscmp(pv, L"0.0.0.0") != 0);
                RegCloseKey(hk);
                if (ok) return true;
            }
        }
    }
    return false;
}

bool GetEmbeddedPayload(const uint8_t*& outPtr, DWORD& outSize) {
    outPtr = nullptr; outSize = 0;
    HRSRC hr = FindResourceW(nullptr, MAKEINTRESOURCEW(IDR_STRATUM_PAYLOAD), RT_RCDATA);
    if (!hr) return false;
    DWORD sz = SizeofResource(nullptr, hr);
    HGLOBAL hg = LoadResource(nullptr, hr);
    if (!hg || sz < 64) return false;
    const void* p = LockResource(hg);
    if (!p) return false;
    const uint8_t* b = static_cast<const uint8_t*>(p);
    if (b[0] != 'P' || b[1] != 'K') return false;
    outPtr = b; outSize = sz;
    return true;
}

std::string ComputeSha256Hex(const uint8_t* data, DWORD len) {
    BCRYPT_ALG_HANDLE hAlg = nullptr;
    BCRYPT_HASH_HANDLE hHash = nullptr;
    if (BCryptOpenAlgorithmProvider(&hAlg, BCRYPT_SHA256_ALGORITHM, nullptr, 0) != 0) return {};
    DWORD hashObjSize = 0, cbData = 0;
    BCryptGetProperty(hAlg, BCRYPT_OBJECT_LENGTH, reinterpret_cast<PUCHAR>(&hashObjSize), sizeof(DWORD), &cbData, 0);
    std::vector<uint8_t> hashObj(hashObjSize);
    uint8_t digest[32]{};
    std::string hex;
    if (BCryptCreateHash(hAlg, &hHash, hashObj.data(), hashObjSize, nullptr, 0, 0) == 0) {
        if (BCryptHashData(hHash, const_cast<PUCHAR>(data), len, 0) == 0 &&
            BCryptFinishHash(hHash, digest, 32, 0) == 0) {
            static const char kHex[] = "0123456789abcdef";
            hex.reserve(64);
            for (int i = 0; i < 32; ++i) {
                hex.push_back(kHex[(digest[i] >> 4) & 0xF]);
                hex.push_back(kHex[digest[i] & 0xF]);
            }
        }
        BCryptDestroyHash(hHash);
    }
    BCryptCloseAlgorithmProvider(hAlg, 0);
    return hex;
}

bool PickFolderW(HWND owner, const wchar_t* title, std::wstring& outPath) {
    IFileOpenDialog* pDlg = nullptr;
    bool ok = false;
    if (SUCCEEDED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&pDlg))) && pDlg) {
        DWORD opts = 0;
        if (SUCCEEDED(pDlg->GetOptions(&opts))) {
            pDlg->SetOptions(opts | FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST);
        }
        pDlg->SetTitle(title);
        if (SUCCEEDED(pDlg->Show(owner))) {
            IShellItem* pItem = nullptr;
            if (SUCCEEDED(pDlg->GetResult(&pItem)) && pItem) {
                PWSTR psz = nullptr;
                if (SUCCEEDED(pItem->GetDisplayName(SIGDN_FILESYSPATH, &psz)) && psz) {
                    outPath = psz;
                    CoTaskMemFree(psz);
                    ok = true;
                }
                pItem->Release();
            }
        }
        pDlg->Release();
    }
    return ok;
}

bool CreateShortcutW(const std::wstring& lnkPath, const std::wstring& targetExe, const std::wstring& workDir, const std::wstring& desc) {
    IShellLinkW* psl = nullptr;
    if (FAILED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&psl))) || !psl) return false;
    psl->SetPath(targetExe.c_str());
    psl->SetWorkingDirectory(workDir.c_str());
    psl->SetDescription(desc.c_str());
    psl->SetIconLocation(targetExe.c_str(), 0);
    IPersistFile* ppf = nullptr;
    bool ok = false;
    if (SUCCEEDED(psl->QueryInterface(IID_PPV_ARGS(&ppf))) && ppf) {
        ok = SUCCEEDED(ppf->Save(lnkPath.c_str(), TRUE));
        ppf->Release();
    }
    psl->Release();
    return ok;
}

bool RunHiddenTarExtract(const std::wstring& zipPath, const std::wstring& destDir, DWORD& outExitCode) {
    wchar_t sysDir[MAX_PATH]{};
    GetSystemDirectoryW(sysDir, MAX_PATH);
    std::wstring tarExe = std::wstring(sysDir) + L"\\tar.exe";
    std::wstring cmd = L"\"" + tarExe + L"\" -xf \"" + zipPath + L"\" -C \"" + destDir + L"\"";
    std::vector<wchar_t> cmdBuf(cmd.begin(), cmd.end());
    cmdBuf.push_back(L'\0');

    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(tarExe.c_str(), cmdBuf.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, destDir.c_str(), &si, &pi)) {
        outExitCode = GetLastError();
        return false;
    }
    WaitForSingleObject(pi.hProcess, INFINITE);
    GetExitCodeProcess(pi.hProcess, &outExitCode);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return outExitCode == 0;
}

bool WriteTextUtf8(const std::wstring& path, const std::string& content) {
    HANDLE h = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    DWORD wr = 0;
    BOOL ok = WriteFile(h, content.data(), static_cast<DWORD>(content.size()), &wr, nullptr);
    CloseHandle(h);
    return ok && wr == content.size();
}

struct InstallOptions {
    std::wstring installDir;
    std::wstring dataDir;
    std::string  langCode;
    int          langIdx = 0;
    bool desktopShortcut = true;
    bool startMenuShortcut = true;
    bool launchAfter = true;
};

bool PerformInstall(const InstallOptions& opt, HWND notifyHwnd, std::wstring& outError) {
    const SetupLocale& L = kLocales[std::clamp(opt.langIdx, 0, 7)];
    auto report = [&](int pct, const wchar_t* msg) {
        if (notifyHwnd) {
            auto* copy = new std::wstring(msg);
            PostMessageW(notifyHwnd, WM_SETUP_PROGRESS, static_cast<WPARAM>(pct), reinterpret_cast<LPARAM>(copy));
        }
    };

    report(10, L.progCheck);
    const uint8_t* payload = nullptr;
    DWORD payloadSize = 0;
    if (!GetEmbeddedPayload(payload, payloadSize)) {
        outError = L"Embedded STRATUM package is corrupted or missing.";
        return false;
    }

    std::wstring instDir = TrimBackslashes(opt.installDir);
    std::wstring dataDir = TrimBackslashes(opt.dataDir);
    if (instDir.empty() || dataDir.empty()) {
        outError = L"Please specify valid installation and storage folders.";
        return false;
    }

    report(22, L.progDirs);
    if (!EnsureDirsW(instDir)) {
        outError = L"Failed to create application folder: " + instDir;
        return false;
    }
    std::wstring profilesDir = dataDir + L"\\profiles";
    std::wstring cacheDir    = dataDir + L"\\downloads_cache";
    if (!EnsureDirsW(profilesDir) || !EnsureDirsW(cacheDir)) {
        outError = L"Failed to create storage folder: " + dataDir;
        return false;
    }

    report(38, L.progPrep);
    wchar_t tmpDir[MAX_PATH]{};
    GetTempPathW(MAX_PATH, tmpDir);
    std::wstring tmpZip = std::wstring(tmpDir) + L"stratum_setup_payload_" + std::to_wstring(GetCurrentProcessId()) + L".zip";
    HANDLE hZip = CreateFileW(tmpZip.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_TEMPORARY, nullptr);
    if (hZip == INVALID_HANDLE_VALUE) {
        outError = L"Failed to write temporary archive.";
        return false;
    }
    DWORD written = 0;
    BOOL wrOk = WriteFile(hZip, payload, payloadSize, &written, nullptr);
    CloseHandle(hZip);
    if (!wrOk || written != payloadSize) {
        DeleteFileW(tmpZip.c_str());
        outError = L"Failed writing temporary package (insufficient disk space).";
        return false;
    }

    report(58, L.progExtract);
    DWORD tarExit = 0;
    bool exOk = RunHiddenTarExtract(tmpZip, instDir, tarExit);
    DeleteFileW(tmpZip.c_str());
    if (!exOk) {
        outError = L"Extraction failed (tar.exe code " + std::to_wstring(tarExit) + L"). Close STRATUM if running.";
        return false;
    }

    std::wstring uiExe = instDir + L"\\StratumUI.exe";
    if (GetFileAttributesW(uiExe.c_str()) == INVALID_FILE_ATTRIBUTES) {
        outError = L"StratumUI.exe missing after extraction in " + instDir;
        return false;
    }

    report(78, L.progConfig);
    std::wstring cfgPath = instDir + L"\\stratum.settings.json";
    if (GetFileAttributesW(cfgPath.c_str()) == INVALID_FILE_ATTRIBUTES) {
        std::string lang = !opt.langCode.empty() ? opt.langCode : std::string(L.code);
        std::string json =
            "{\n"
            "  \"language\": \"" + JsonEscape(lang) + "\",\n"
            "  \"defaultMode\": \"player\",\n"
            "  \"onboardingDone\": false,\n"
            "  \"profilesDir\": \"" + JsonEscape(WideToUtf8(profilesDir)) + "\",\n"
            "  \"casCacheDir\": \"" + JsonEscape(WideToUtf8(cacheDir)) + "\"\n"
            "}\n";
        WriteTextUtf8(cfgPath, json);
    }

    report(90, L.progShortcuts);
    HRESULT hrCom = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    if (opt.desktopShortcut) {
        PWSTR desk = nullptr;
        if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Desktop, 0, nullptr, &desk)) && desk) {
            CreateShortcutW(std::wstring(desk) + L"\\STRATUM.lnk", uiExe, instDir, L"STRATUM Mod Manager");
            CoTaskMemFree(desk);
        }
    }
    if (opt.startMenuShortcut) {
        PWSTR programs = nullptr;
        if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Programs, 0, nullptr, &programs)) && programs) {
            std::wstring smDir = std::wstring(programs) + L"\\STRATUM";
            EnsureDirsW(smDir);
            CreateShortcutW(smDir + L"\\STRATUM.lnk", uiExe, instDir, L"STRATUM Mod Manager");
            CoTaskMemFree(programs);
        }
    }
    if (SUCCEEDED(hrCom)) CoUninitialize();

    report(100, L.progDone);
    return true;
}

void UpdateDataDriveHint() {
    if (!g_edData || !g_lblDataFree) return;
    wchar_t buf[MAX_PATH]{};
    GetWindowTextW(g_edData, buf, MAX_PATH);
    uint64_t freeB = GetDriveFreeBytesW(buf);
    const auto& L = CurLoc();
    std::wstring txt = freeB > 0
        ? (std::wstring(L.freePref) + FormatGbW(freeB) + L.freeSafeguard)
        : std::wstring(L.freeFallback);
    SetWindowTextW(g_lblDataFree, txt.c_str());
}

void ApplyLocaleTexts() {
    const auto& L = CurLoc();
    std::wstring titleTxt = std::wstring(L.titlePref) + Utf8ToWide(STRATUM_VERSION_STR);
    SetWindowTextW(g_lblTitle, titleTxt.c_str());
    SetWindowTextW(g_lblSub, L.sub);

    SetWindowTextW(g_lblWelHead, L.welHead);
    SetWindowTextW(g_lblWelBody, L.welBody);
    SetWindowTextW(g_lblWelPick, L.welPick);
    SetWindowTextW(g_btnNext, L.btnNext);

    SetWindowTextW(g_lblInstDir, L.lblInstDir);
    SetWindowTextW(g_btnBrowseInst, L.btnBrowse);
    SetWindowTextW(g_lblDataDir, L.lblDataDir);
    SetWindowTextW(g_btnBrowseData, L.btnBrowse);
    UpdateDataDriveHint();

    SetWindowTextW(g_chkDesktop, L.chkDesktop);
    SetWindowTextW(g_chkStartMenu, L.chkStart);
    SetWindowTextW(g_chkLaunch, L.chkLaunch);
    SetWindowTextW(g_lblWv2, IsWebView2Installed() ? L.wv2Ok : L.wv2Warn);
    if (!g_installing && !g_installedOk) SetWindowTextW(g_lblStatus, L.statusReady);
    SetWindowTextW(g_btnBack, L.btnBack);
    SetWindowTextW(g_btnCancel, g_installedOk ? L.btnClose : L.btnCancel);
    SetWindowTextW(g_btnInstall, g_installedOk ? L.btnFinish : L.btnInstall);

    for (int i = 0; i < 8; ++i) InvalidateRect(g_btnLang[i], nullptr, TRUE);
    InvalidateRect(g_hwnd, nullptr, TRUE);
}

void ShowStep(int step) {
    g_step = step;
    int s0 = (step == 0) ? SW_SHOW : SW_HIDE;
    int s1 = (step == 1) ? SW_SHOW : SW_HIDE;

    ShowWindow(g_lblWelHead, s0);
    ShowWindow(g_lblWelBody, s0);
    ShowWindow(g_lblWelPick, s0);
    for (int i = 0; i < 8; ++i) ShowWindow(g_btnLang[i], s0);
    ShowWindow(g_btnNext, s0);

    ShowWindow(g_lblInstDir, s1);
    ShowWindow(g_edInstall, s1);
    ShowWindow(g_btnBrowseInst, s1);
    ShowWindow(g_lblDataDir, s1);
    ShowWindow(g_edData, s1);
    ShowWindow(g_btnBrowseData, s1);
    ShowWindow(g_lblDataFree, s1);
    ShowWindow(g_chkDesktop, s1);
    ShowWindow(g_chkStartMenu, s1);
    ShowWindow(g_chkLaunch, s1);
    ShowWindow(g_lblWv2, s1);
    ShowWindow(g_progress, s1);
    ShowWindow(g_lblStatus, s1);
    ShowWindow(g_btnBack, s1);
    ShowWindow(g_btnInstall, s1);

    // Reposition Cancel cleanly on Step 0 vs Step 1
    if (step == 0) {
        MoveWindow(g_btnCancel, 300, 434, 114, 38, TRUE);
    } else {
        MoveWindow(g_btnCancel, 286, 434, 108, 38, TRUE);
    }
    InvalidateRect(g_hwnd, nullptr, TRUE);
}

void DrawOwnerButton(const DRAWITEMSTRUCT* dis) {
    HDC hdc = dis->hDC;
    RECT rc = dis->rcItem;
    int id  = static_cast<int>(dis->CtlID);
    bool pressed  = (dis->itemState & ODS_SELECTED) != 0;
    bool disabled = (dis->itemState & ODS_DISABLED) != 0;
    bool focused  = (dis->itemState & ODS_FOCUS) != 0;

    // 1. Custom Owner-Drawn Dark Checkboxes (100% crisp white text — never black!)
    if (id == IDC_CHK_DESKTOP || id == IDC_CHK_STARTMENU || id == IDC_CHK_LAUNCH) {
        bool checked = (id == IDC_CHK_DESKTOP) ? g_chkDesktopVal :
                       (id == IDC_CHK_STARTMENU) ? g_chkStartVal : g_chkLaunchVal;
        FillRect(hdc, &rc, g_brBg);

        RECT box = { rc.left + 1, rc.top + 2, rc.left + 19, rc.top + 20 };
        HBRUSH bFill = CreateSolidBrush(checked ? RGB(14, 116, 144) : kColEditBg);
        HPEN pBord   = CreatePen(PS_SOLID, 1, checked ? kColCyan : (focused ? kColGold : kColBorder));
        HGDIOBJ oldB = SelectObject(hdc, bFill);
        HGDIOBJ oldP = SelectObject(hdc, pBord);
        RoundRect(hdc, box.left, box.top, box.right, box.bottom, 5, 5);
        SelectObject(hdc, oldB);
        SelectObject(hdc, oldP);
        DeleteObject(bFill);
        DeleteObject(pBord);

        if (checked) {
            HPEN pChk = CreatePen(PS_SOLID, 2, RGB(240, 253, 255));
            HGDIOBJ op2 = SelectObject(hdc, pChk);
            MoveToEx(hdc, box.left + 4, box.top + 9, nullptr);
            LineTo(hdc, box.left + 8, box.top + 13);
            LineTo(hdc, box.left + 14, box.top + 5);
            SelectObject(hdc, op2);
            DeleteObject(pChk);
        }

        wchar_t txt[256]{};
        GetWindowTextW(dis->hwndItem, txt, 256);
        RECT trc = { rc.left + 28, rc.top, rc.right, rc.bottom };
        SetBkMode(hdc, TRANSPARENT);
        SetTextColor(hdc, disabled ? kColMuted : kColText);
        HGDIOBJ oldF = SelectObject(hdc, g_fBody);
        DrawTextW(hdc, txt, -1, &trc, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
        SelectObject(hdc, oldF);
        return;
    }

    // 2. Language Cards (Step 0)
    if (id >= IDC_BTN_LANG_BASE && id < IDC_BTN_LANG_BASE + 8) {
        int idx = id - IDC_BTN_LANG_BASE;
        bool active = (idx == g_langIdx);
        COLORREF bg  = active ? kColCardAct : (pressed ? RGB(22, 32, 50) : kColCard);
        COLORREF brd = active ? kColGold : (focused ? kColCyan : kColBorder);
        HBRUSH br = CreateSolidBrush(bg);
        HPEN   pn = CreatePen(PS_SOLID, active ? 2 : 1, brd);
        HGDIOBJ ob = SelectObject(hdc, br);
        HGDIOBJ op = SelectObject(hdc, pn);
        FillRect(hdc, &rc, g_brBg);
        RoundRect(hdc, rc.left, rc.top, rc.right, rc.bottom, 10, 10);
        SelectObject(hdc, ob);
        SelectObject(hdc, op);
        DeleteObject(br);
        DeleteObject(pn);

        // Indicator dot
        HBRUSH dotBr = CreateSolidBrush(active ? kColCyan : RGB(58, 74, 100));
        HPEN dotPn   = CreatePen(PS_SOLID, 1, active ? kColCyan : RGB(58, 74, 100));
        ob = SelectObject(hdc, dotBr); op = SelectObject(hdc, dotPn);
        int cy = (rc.top + rc.bottom) / 2;
        Ellipse(hdc, rc.left + 14, cy - 4, rc.left + 22, cy + 4);
        SelectObject(hdc, ob); SelectObject(hdc, op);
        DeleteObject(dotBr); DeleteObject(dotPn);

        RECT trc = { rc.left + 30, rc.top, rc.right - 10, rc.bottom };
        SetBkMode(hdc, TRANSPARENT);
        SetTextColor(hdc, active ? kColGoldHi : kColText);
        HGDIOBJ oldF = SelectObject(hdc, active ? g_fLabel : g_fBody);
        DrawTextW(hdc, kLocales[idx].langLabel, -1, &trc, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
        SelectObject(hdc, oldF);
        return;
    }

    // 3. Primary Gold CTA Buttons (Next / Install / Finish) vs Secondary Dark Buttons (Back / Cancel / Browse)
    bool isPrimary = (id == IDC_BTN_NEXT || id == IDC_BTN_INSTALL);
    COLORREF bg  = isPrimary
        ? (disabled ? RGB(90, 82, 62) : (pressed ? RGB(194, 155, 86) : kColGold))
        : (disabled ? RGB(16, 22, 34) : (pressed ? RGB(30, 44, 68) : kColCard));
    COLORREF brd = isPrimary
        ? (disabled ? RGB(110, 100, 76) : kColGoldHi)
        : (focused ? kColCyan : kColBorder);
    COLORREF fg  = isPrimary ? kColGoldDark : (disabled ? RGB(100, 116, 139) : kColText);

    FillRect(hdc, &rc, g_brBg);
    HBRUSH br = CreateSolidBrush(bg);
    HPEN   pn = CreatePen(PS_SOLID, 1, brd);
    HGDIOBJ ob = SelectObject(hdc, br);
    HGDIOBJ op = SelectObject(hdc, pn);
    RoundRect(hdc, rc.left, rc.top, rc.right, rc.bottom, 8, 8);
    SelectObject(hdc, ob);
    SelectObject(hdc, op);
    DeleteObject(br);
    DeleteObject(pn);

    wchar_t txt[128]{};
    GetWindowTextW(dis->hwndItem, txt, 128);
    SetBkMode(hdc, TRANSPARENT);
    SetTextColor(hdc, fg);
    HGDIOBJ oldF = SelectObject(hdc, isPrimary ? g_fBtn : g_fBody);
    DrawTextW(hdc, txt, -1, &rc, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    SelectObject(hdc, oldF);
}

void StartGuiInstall() {
    if (g_installing) return;
    if (g_installedOk) {
        if (g_chkLaunchVal && !g_finalInstallDir.empty()) {
            std::wstring exe = g_finalInstallDir + L"\\StratumUI.exe";
            ShellExecuteW(nullptr, L"open", exe.c_str(), nullptr, g_finalInstallDir.c_str(), SW_SHOWNORMAL);
        }
        DestroyWindow(g_hwnd);
        return;
    }

    InstallOptions opt;
    wchar_t buf1[MAX_PATH]{}, buf2[MAX_PATH]{};
    GetWindowTextW(g_edInstall, buf1, MAX_PATH);
    GetWindowTextW(g_edData, buf2, MAX_PATH);
    opt.installDir        = buf1;
    opt.dataDir           = buf2;
    opt.langCode          = CurLoc().code;
    opt.langIdx           = g_langIdx;
    opt.desktopShortcut   = g_chkDesktopVal;
    opt.startMenuShortcut = g_chkStartVal;
    opt.launchAfter       = g_chkLaunchVal;

    g_installing = true;
    g_finalInstallDir = TrimBackslashes(opt.installDir);
    EnableWindow(g_btnInstall, FALSE);
    EnableWindow(g_btnCancel, FALSE);
    EnableWindow(g_btnBack, FALSE);
    EnableWindow(g_edInstall, FALSE);
    EnableWindow(g_edData, FALSE);
    EnableWindow(g_btnBrowseInst, FALSE);
    EnableWindow(g_btnBrowseData, FALSE);

    HWND hTarget = g_hwnd;
    std::thread([opt, hTarget]() {
        std::wstring err;
        bool ok = PerformInstall(opt, hTarget, err);
        auto* msg = new std::wstring(ok ? L"" : err);
        PostMessageW(hTarget, WM_SETUP_DONE, ok ? 1 : 0, reinterpret_cast<LPARAM>(msg));
    }).detach();
}

LRESULT CALLBACK SetupWndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_CREATE: {
        BOOL dark = TRUE;
        DwmSetWindowAttribute(hwnd, 20, &dark, sizeof(dark));

        g_brBg   = CreateSolidBrush(kColBg);
        g_brEdit = CreateSolidBrush(kColEditBg);

        g_fTitle = CreateFontW(27, 0, 0, 0, FW_BOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI");
        g_fHead  = CreateFontW(21, 0, 0, 0, FW_BOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI");
        g_fSub   = CreateFontW(15, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI");
        g_fLabel = CreateFontW(15, 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI");
        g_fBody  = CreateFontW(15, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI");
        g_fMono  = CreateFontW(15, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Consolas");
        g_fBtn   = CreateFontW(15, 0, 0, 0, FW_BOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI");

        auto mkStatic = [&](const wchar_t* txt, int x, int y, int w, int h, HFONT f, int id) {
            HWND s = CreateWindowExW(0, L"STATIC", txt, WS_CHILD | WS_VISIBLE | SS_LEFT, x, y, w, h, hwnd,
                                     reinterpret_cast<HMENU>(static_cast<intptr_t>(id)), nullptr, nullptr);
            SendMessageW(s, WM_SETFONT, reinterpret_cast<WPARAM>(f), TRUE);
            return s;
        };
        auto mkOwnerBtn = [&](const wchar_t* txt, int x, int y, int w, int h, int id) {
            return CreateWindowExW(0, L"BUTTON", txt, WS_CHILD | WS_VISIBLE | BS_OWNERDRAW, x, y, w, h, hwnd,
                                   reinterpret_cast<HMENU>(static_cast<intptr_t>(id)), nullptr, nullptr);
        };

        // Shared Header
        g_lblTitle = mkStatic(L"", 28, 20, 566, 32, g_fTitle, IDC_LBL_TITLE);
        g_lblSub   = mkStatic(L"", 28, 54, 566, 22, g_fSub,   IDC_LBL_SUB);

        // ---- STEP 0: WELCOME + 8-LANGUAGE SELECTOR ----
        g_lblWelHead = mkStatic(L"", 28, 96, 566, 26, g_fHead,  IDC_LBL_WEL_HEAD);
        g_lblWelBody = mkStatic(L"", 28, 128, 566, 46, g_fBody, IDC_LBL_WEL_BODY);
        g_lblWelPick = mkStatic(L"", 28, 186, 566, 22, g_fLabel, IDC_LBL_WEL_PICK);

        for (int i = 0; i < 8; ++i) {
            int col = i % 2;
            int row = i / 2;
            int bx = 28 + col * 288;
            int by = 216 + row * 48;
            g_btnLang[i] = mkOwnerBtn(kLocales[i].langLabel, bx, by, 276, 40, IDC_BTN_LANG_BASE + i);
        }
        g_btnNext = mkOwnerBtn(L"", 424, 434, 168, 38, IDC_BTN_NEXT);

        // ---- STEP 1: PATHS, OPTIONS & INSTALL ----
        g_lblInstDir = mkStatic(L"", 28, 94, 566, 22, g_fLabel, IDC_LBL_INST_DIR);
        g_edInstall = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", DefaultInstallDirW().c_str(),
            WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL, 28, 118, 456, 30, hwnd,
            reinterpret_cast<HMENU>(IDC_EDIT_INSTALL), nullptr, nullptr);
        SendMessageW(g_edInstall, WM_SETFONT, reinterpret_cast<WPARAM>(g_fMono), TRUE);
        g_btnBrowseInst = mkOwnerBtn(L"", 492, 118, 100, 30, IDC_BTN_BROWSE_INST);

        g_lblDataDir = mkStatic(L"", 28, 164, 566, 22, g_fLabel, IDC_LBL_DATA_DIR);
        g_edData = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", RecommendedDataDirW().c_str(),
            WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL, 28, 188, 456, 30, hwnd,
            reinterpret_cast<HMENU>(IDC_EDIT_DATA), nullptr, nullptr);
        SendMessageW(g_edData, WM_SETFONT, reinterpret_cast<WPARAM>(g_fMono), TRUE);
        g_btnBrowseData = mkOwnerBtn(L"", 492, 188, 100, 30, IDC_BTN_BROWSE_DATA);

        g_lblDataFree = mkStatic(L"", 28, 224, 566, 20, g_fBody, IDC_LBL_DATA_FREE);

        g_chkDesktop   = mkOwnerBtn(L"", 28, 256, 560, 24, IDC_CHK_DESKTOP);
        g_chkStartMenu = mkOwnerBtn(L"", 28, 284, 560, 24, IDC_CHK_STARTMENU);
        g_chkLaunch    = mkOwnerBtn(L"", 28, 312, 560, 24, IDC_CHK_LAUNCH);

        g_lblWv2 = mkStatic(L"", 28, 346, 566, 20, g_fBody, IDC_LBL_WV2);

        g_progress = CreateWindowExW(0, PROGRESS_CLASSW, nullptr, WS_CHILD | WS_VISIBLE | PBS_SMOOTH,
            28, 376, 564, 16, hwnd, reinterpret_cast<HMENU>(IDC_PROGRESS), nullptr, nullptr);
        SendMessageW(g_progress, PBM_SETRANGE, 0, MAKELPARAM(0, 100));

        g_lblStatus = mkStatic(L"", 28, 400, 566, 22, g_fBody, IDC_LBL_STATUS);

        g_btnBack    = mkOwnerBtn(L"", 28,  434, 114, 38, IDC_BTN_BACK);
        g_btnCancel  = mkOwnerBtn(L"", 286, 434, 108, 38, IDC_BTN_CANCEL);
        g_btnInstall = mkOwnerBtn(L"", 404, 434, 188, 38, IDC_BTN_INSTALL);

        ApplyLocaleTexts();
        ShowStep(0);
        return 0;
    }
    case WM_DRAWITEM: {
        DrawOwnerButton(reinterpret_cast<const DRAWITEMSTRUCT*>(lp));
        return TRUE;
    }
    case WM_CTLCOLORSTATIC: {
        HDC hdc = reinterpret_cast<HDC>(wp);
        HWND ctl = reinterpret_cast<HWND>(lp);
        int id = GetDlgCtrlID(ctl);
        SetBkColor(hdc, kColBg);
        if (id == IDC_LBL_DATA_FREE) SetTextColor(hdc, kColCyan);
        else if (id == IDC_LBL_WV2) SetTextColor(hdc, IsWebView2Installed() ? kColOk : kColWarn);
        else if (id == IDC_LBL_STATUS) SetTextColor(hdc, g_installedOk ? kColOk : kColMuted);
        else if (id == IDC_LBL_SUB || id == IDC_LBL_WEL_BODY) SetTextColor(hdc, kColMuted);
        else if (id == IDC_LBL_WEL_HEAD) SetTextColor(hdc, kColGoldHi);
        else SetTextColor(hdc, kColText);
        return reinterpret_cast<LRESULT>(g_brBg);
    }
    case WM_CTLCOLOREDIT: {
        HDC hdc = reinterpret_cast<HDC>(wp);
        SetBkColor(hdc, kColEditBg);
        SetTextColor(hdc, kColText);
        return reinterpret_cast<LRESULT>(g_brEdit);
    }
    case WM_ERASEBKGND: {
        HDC hdc = reinterpret_cast<HDC>(wp);
        RECT rc{};
        GetClientRect(hwnd, &rc);
        FillRect(hdc, &rc, g_brBg);
        // Subtle metallic gold top bar
        RECT topBar = { 0, 0, rc.right, 4 };
        HBRUSH accent = CreateSolidBrush(kColGold);
        FillRect(hdc, &topBar, accent);
        DeleteObject(accent);
        // Subtle separator line below header
        RECT sep = { 28, 82, rc.right - 28, 83 };
        HBRUSH sepBr = CreateSolidBrush(RGB(34, 46, 68));
        FillRect(hdc, &sep, sepBr);
        DeleteObject(sepBr);
        return 1;
    }
    case WM_COMMAND: {
        int id = LOWORD(wp);
        int code = HIWORD(wp);
        if (id >= IDC_BTN_LANG_BASE && id < IDC_BTN_LANG_BASE + 8) {
            g_langIdx = id - IDC_BTN_LANG_BASE;
            ApplyLocaleTexts();
        } else if (id == IDC_BTN_NEXT) {
            ShowStep(1);
        } else if (id == IDC_BTN_BACK && !g_installing) {
            ShowStep(0);
        } else if (id == IDC_EDIT_DATA && code == EN_CHANGE) {
            UpdateDataDriveHint();
        } else if (id == IDC_BTN_BROWSE_INST && !g_installing) {
            std::wstring p;
            if (PickFolderW(hwnd, CurLoc().browseInstTitle, p)) {
                SetWindowTextW(g_edInstall, (TrimBackslashes(p) + L"\\STRATUM").c_str());
            }
        } else if (id == IDC_BTN_BROWSE_DATA && !g_installing) {
            std::wstring p;
            if (PickFolderW(hwnd, CurLoc().browseDataTitle, p)) {
                SetWindowTextW(g_edData, TrimBackslashes(p).c_str());
                UpdateDataDriveHint();
            }
        } else if (id == IDC_CHK_DESKTOP && !g_installing) {
            g_chkDesktopVal = !g_chkDesktopVal;
            InvalidateRect(g_chkDesktop, nullptr, TRUE);
        } else if (id == IDC_CHK_STARTMENU && !g_installing) {
            g_chkStartVal = !g_chkStartVal;
            InvalidateRect(g_chkStartMenu, nullptr, TRUE);
        } else if (id == IDC_CHK_LAUNCH && !g_installing) {
            g_chkLaunchVal = !g_chkLaunchVal;
            InvalidateRect(g_chkLaunch, nullptr, TRUE);
        } else if (id == IDC_BTN_INSTALL) {
            StartGuiInstall();
        } else if (id == IDC_BTN_CANCEL) {
            if (!g_installing) DestroyWindow(hwnd);
        }
        return 0;
    }
    case WM_SETUP_PROGRESS: {
        auto* msgStr = reinterpret_cast<std::wstring*>(lp);
        SendMessageW(g_progress, PBM_SETPOS, wp, 0);
        if (msgStr) {
            SetWindowTextW(g_lblStatus, msgStr->c_str());
            delete msgStr;
        }
        return 0;
    }
    case WM_SETUP_DONE: {
        bool ok = (wp != 0);
        auto* errStr = reinterpret_cast<std::wstring*>(lp);
        g_installing = false;
        const auto& L = CurLoc();
        if (ok) {
            g_installedOk = true;
            SendMessageW(g_progress, PBM_SETPOS, 100, 0);
            SetWindowTextW(g_lblStatus, L.statusDone);
            SetWindowTextW(g_btnInstall, L.btnFinish);
            SetWindowTextW(g_btnCancel, L.btnClose);
            EnableWindow(g_btnInstall, TRUE);
            EnableWindow(g_btnCancel, TRUE);
            InvalidateRect(g_hwnd, nullptr, TRUE);
        } else {
            EnableWindow(g_btnInstall, TRUE);
            EnableWindow(g_btnCancel, TRUE);
            EnableWindow(g_btnBack, TRUE);
            EnableWindow(g_edInstall, TRUE);
            EnableWindow(g_edData, TRUE);
            EnableWindow(g_btnBrowseInst, TRUE);
            EnableWindow(g_btnBrowseData, TRUE);
            std::wstring em = (errStr && !errStr->empty()) ? *errStr : L"Installation error.";
            SetWindowTextW(g_lblStatus, (L"⚠ " + em).c_str());
            MessageBoxW(hwnd, em.c_str(), L"STRATUM Setup", MB_ICONERROR | MB_OK);
        }
        delete errStr;
        return 0;
    }
    case WM_CLOSE:
        if (!g_installing) DestroyWindow(hwnd);
        return 0;
    case WM_DESTROY:
        if (g_brBg) DeleteObject(g_brBg);
        if (g_brEdit) DeleteObject(g_brEdit);
        if (g_fTitle) DeleteObject(g_fTitle);
        if (g_fHead) DeleteObject(g_fHead);
        if (g_fSub) DeleteObject(g_fSub);
        if (g_fLabel) DeleteObject(g_fLabel);
        if (g_fBody) DeleteObject(g_fBody);
        if (g_fMono) DeleteObject(g_fMono);
        if (g_fBtn) DeleteObject(g_fBtn);
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

} // namespace

int WINAPI wWinMain(HINSTANCE hInst, HINSTANCE, PWSTR, int nShow) {
    g_langIdx = DetectDefaultLangIdx();

    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    bool doVerify = false;
    bool doSilent = false;
    InstallOptions cliOpt;
    cliOpt.installDir = DefaultInstallDirW();
    cliOpt.dataDir    = RecommendedDataDirW();
    cliOpt.langIdx    = g_langIdx;
    cliOpt.langCode   = CurLoc().code;

    for (int i = 1; i < argc; ++i) {
        std::wstring a = argv[i];
        if (a == L"--verify") doVerify = true;
        else if (a == L"--silent") doSilent = true;
        else if (a == L"--no-shortcuts") { cliOpt.desktopShortcut = false; cliOpt.startMenuShortcut = false; }
        else if (a == L"--no-launch") cliOpt.launchAfter = false;
        else if (a.rfind(L"--install-dir=", 0) == 0) cliOpt.installDir = a.substr(14);
        else if (a.rfind(L"--data-dir=", 0) == 0) cliOpt.dataDir = a.substr(11);
        else if (a.rfind(L"--lang=", 0) == 0) cliOpt.langCode = WideToUtf8(a.substr(7));
    }
    if (argv) LocalFree(argv);

    if (doVerify) {
        const uint8_t* ptr = nullptr;
        DWORD sz = 0;
        if (!GetEmbeddedPayload(ptr, sz) || sz < 100000) return 2;
        std::string sha = ComputeSha256Hex(ptr, sz);
        if (sha.size() != 64) return 3;
        if (AttachConsole(ATTACH_PARENT_PROCESS)) {
            FILE* f = nullptr;
            freopen_s(&f, "CONOUT$", "w", stdout);
            std::printf("OK STRATUM-Setup v%s payload=%lu sha256=%s\n", STRATUM_VERSION_STR, static_cast<unsigned long>(sz), sha.c_str());
        }
        return 0;
    }

    if (doSilent) {
        std::wstring err;
        bool ok = PerformInstall(cliOpt, nullptr, err);
        return ok ? 0 : 1;
    }

    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    INITCOMMONCONTROLSEX icc{ sizeof(icc), ICC_PROGRESS_CLASS | ICC_STANDARD_CLASSES };
    InitCommonControlsEx(&icc);

    WNDCLASSEXW wc{};
    wc.cbSize        = sizeof(wc);
    wc.lpfnWndProc   = SetupWndProc;
    wc.hInstance     = hInst;
    wc.hIcon         = LoadIconW(hInst, MAKEINTRESOURCEW(IDI_SETUP_ICON));
    wc.hIconSm       = wc.hIcon;
    wc.hCursor       = LoadCursorW(nullptr, IDC_ARROW);
    wc.lpszClassName = L"StratumSetupWindow";
    RegisterClassExW(&wc);

    int w = 636, h = 528;
    int sx = (GetSystemMetrics(SM_CXSCREEN) - w) / 2;
    int sy = (GetSystemMetrics(SM_CYSCREEN) - h) / 2;
    std::wstring winTitle = L"STRATUM Setup v" + Utf8ToWide(STRATUM_VERSION_STR);
    g_hwnd = CreateWindowExW(0, L"StratumSetupWindow", winTitle.c_str(),
        WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX,
        sx, sy, w, h, nullptr, nullptr, hInst, nullptr);
    ShowWindow(g_hwnd, nShow);
    UpdateWindow(g_hwnd);

    MSG m{};
    while (GetMessageW(&m, nullptr, 0, 0) > 0) {
        TranslateMessage(&m);
        DispatchMessageW(&m);
    }
    CoUninitialize();
    return 0;
}
