# STRATUM — Журнал обновлений (Changelog)

Все изменения, исправления и новые релизы STRATUM ведутся строго с повышением версии (SemVer) и публикуются по воздуху (OTA) через `https://api.stratum-core.com/v1/releases/beta/latest.json`.

---

## [1.6.3] — 2026-12-04 (Хотфикс реальных URL разделов Gamer-Mods.ru с ID категорий — без 404!)

### Исправления
- **Точные адреса разделов `gamer-mods.ru` с числовыми ID категорий (`ui/src/ui_backend.cpp`):** кнопка **`🔑 Войти / Открыть сайт`** теперь открывает реальные живые страницы каталога (проверены живым `HTTP 200`: Fallout 4 → `/load/fallout_4/86`, Skyrim SE → `/load/skyrim_se/150`, Cyberpunk 2077 → `/load/cyberpunk_2077/306`, Baldur's Gate 3 → `/load/baldur_gate_3/405`, Bannerlord → `/load/mount_blade_ii_bannerlord/289`, Oblivion Remastered → `/load/oblivion_remastered/421`, Starfield → `/load/starfield/342`, The Witcher 3 → `/load/the_witcher_3_wild_hunt/117` и др.) вместо обрезанного `/load/fallout_4/`, который отдавал 404 на uCoz. Также исправлен фильтр поиска для Baldur's Gate 3, Bannerlord и Witcher 3.
- **Чистая подпись в окне встроенного браузера (`ui/web/app.js`):** при открытии каталога/входа больше не приписывается `.zip` к `Gamer-Mods.ru`.

---

## [1.6.2] — 2026-12-04 (Прямой вход на Gamer-Mods.ru в 1 клик + умный автопоиск по всей сборке с живым прогрессом)

### Улучшения Gamer-Mods.ru (`ui/src/ui_backend.cpp`, `ui/web/app.js`, `ui/web/index.html`)
- **Прямая кнопка `🔑 Войти / Открыть сайт`:** открывает раздел твоей игры на `gamer-mods.ru` (например, `/load/fallout_4/`) во встроенном браузере STRATUM сразу, ещё до поиска — можно залогиниться один раз (куки сохраняются локально в `ui\webview_browser_cache`) и при желании вручную скачать любой русификатор прямо в `translations_dl\`.
- **Умный потоковый автопоиск по всей сборке (не ограничивается первыми 30 модами!):**
  - Приоритизирует моды с `.esm/.esp/.esl` плагинами, автоматически отсеивает уже переведённые слои из `mods_translations\` и технический шум (`Patch Repository`, `Footsteps`, `LUT`, `FX`, `Shaders`, `Fix`, `BodySlide` и др.).
  - Обрезает длинные рекламные подзаголовки после ` - ` / `: ` (с коротким 2-словным фолбэком для поиска uCoz) — находит реальные русификаторы по всей 400–500-модовой сборке!
  - Сканирует чанками по 15 модов с живым обновлением списка находок в реальном времени (`Проверено X из Y • найдено Z`) и кнопкой **`✕ Стоп`**.

---

## [1.6.1] — 2026-12-04 (Скачивание всех прямых внешних модов коллекции в 1 клик + встроенный поиск и установка русификаторов с Gamer-Mods.ru)

### Автоматическая докачка всех внешних прямых модов коллекции (`⬇ Скачать все прямые`)
- **Очередь загрузки в 1 клик (`ui/web/app.js`, `ui/web/index.html`):** вместо ручных кликов по десяткам отдельных ссылок (например, 44 GitHub-архива в *Fallout's Ultimate Adventure (AE)*, включая `CBBE` и `BodySlide Meshes`), STRATUM теперь сам качает все недостающие `[direct]`-архивы коллекции по очереди с живым прогрессом (`[индекс/всего] • МБ/с`), кнопкой **`✕ Стоп`** и автоматической распаковкой/подключением в VFS (`/api/nexus/collection/apply-manifest`) по завершении.

### Поиск и установка русификаторов с Gamer-Mods.ru (`🇷🇺 Gamer-Mods.ru` во вкладке «Русификатор»)
- **Умный поиск по базе `gamer-mods.ru` (`POST /api/translations/gamermods/search`):** поддерживает как ручной поиск по названию мода, так и **автопоиск по активным модам сборки** с фильтрацией по разделу игры (`/load/fallout_4/`, `/load/skyrim_se/`, `/load/starfield/`, `/load/cyberpunk_2077/`, `/load/baldurs_gate_3/`, `/load/mount_blade/` и др.) и локальным кэшем на 24 часа (`cache\gamermods_search_cache.json`).
- **Честная работа через встроенный браузер STRATUM (`POST /api/browser/open` с `destSubdir: "translations_dl"`):** пользователь один раз входит в свой аккаунт на `gamer-mods.ru` во встроенном браузере WebView2 (без обхода авторизации и с сохранением куки локально), скачивает выбранные русификаторы, а STRATUM перехватывает все `.zip`/`.7z`/`.rar` в `translations_dl\`.
- **Подключение в 1 клик (`POST /api/translations/gamermods/apply`):** распаковывает скачанные архивы в изолированный слой `mods_translations\ru\gm_*`, безопасно монтирует их поверх сборки (`MountTranslationLayersSafe`), пробрасывает русские строки поверх патчей (`RunAutoStringForwarder`) и синхронизирует ESL-флаги, перенося обработанные архивы в `translations_dl\_applied\`.

---

## [1.6.0] — 2026-12-04 ("TACTILE": Лёгкий тактильный интерфейс с живыми материалами корпуса, темами под каждую игру, сворачиваемой 3D-панелью VFS, карточками сборок, понятной лентой инструментов и поддержкой .7z / .rar)

### Большое обновление интерфейса (легче, чище, всё под рукой)
- **Переключатель текстуры корпуса в реальном времени (`Карбон` / `Титан` / `Сланец`):** 100% локальные процедурные SVG-текстуры (плетение Карбон 3K, шлифованный анодированный титан, геологический сланец STRATUM), тактильный металлический блик под курсором (`.sheen-surface`, 0% лишней нагрузки в простое) и гравировка паттернов прямо на 3D-пластинах VFS.
- **Динамическая цветовая тема под каждую игру:** при переключении профиля интерфейс автоматически меняет акценты и свечение под игру (Fallout 4 — сталь/циан, Skyrim/Oblivion — северное сияние, Cyberpunk 2077 — неон Найт-Сити, S.T.A.L.K.E.R. 2 — янтарь аномалии, Baldur's Gate 3 / Witcher 3 / Elden Ring — золото и багрянец, Mount & Blade II: Bannerlord — имперская бронза и сталь).
- **Сворачиваемая правая 3D-панель VFS (`3D VFS` в шапке и `Свернуть →` на панели):** одним кликом освобождает ~338 px полезной ширины окна для работы со списками модов и сохраняет выбор между запусками.
- **Обновлённая «Главная» — живой Hero-баннер + колода сборок в 1 клик:**
  - Локальный процедурный `<canvas>`-фон под стиль игры (автоматически останавливается при переходе на другие вкладки или запуске игры — `~0%` нагрузки на GPU) + кнопка **`🖼 Свой скрин`** для установки собственного скриншота обложки на любую сборку.
  - **Колода «Мои сборки» прямо под баннером:** наглядные плитки всех сборок с мгновенным переключением VFS и темы + крупные карточки **`✨ Новая сборка`** и **`🌐 Скачать готовую`**.
- **Больше никаких обрезанных иконок в «Мои моды»:** перегруженная строка разделена на чистый поиск/фильтры и отдельную переносящуюся ленту инструментов с понятными человеческими подписями (`✨ Новая сборка`, `🛠 Утилиты`, `🎛 Твики`, `🧩 Патчер`, `⇅ Сортировка`, `📦 .stratumlist`, `🖥 Экран`, `💾 Сейвы`, `+ Свой мод`) — ни одна кнопка больше не уезжает за край экрана!
- **Дружелюбный гид «3 простых шага» для новых пустых сборок:** сразу после создания новой сборки вместо пустого экрана STRATUM показывает 3 понятные карточки действий (`1. Скачай утилиты` → `2. Добавь моды или коллекцию` → `3. Настрой игру и порядок`).

### Распаковка `.7z` и `.rar`, Smart Sorter v2 и полная поддержка 4K / High-DPI мониторов и ТВ
- **Нативное масштабирование Per-Monitor DPI + 4K ТВ (`150–300%`, `ui/src/stratum_ui.cpp`):** окно STRATUM теперь автоматически масштабируется под реальный DPI экрана (`1080p`, `1440p`, `4K` мониторы и `4K` ТВ на `250–300%` масштабе Windows), корректно обрабатывает перетаскивание между мониторами (`WM_DPICHANGED`), не перекрывает панель задач и мягко подстраивает масштаб WebView2, сохраняя кристальную чёткость шрифтов и векторов в 4K.
- **Автораспаковка `.7z` и `.rar` (`core/engines/tool_hub.cpp`, `core/pack/stratum_list.cpp`):** Tool Hub и установщик `.stratumlist` теперь автоматически находят установленный `7z.exe` / `7za.exe` (рядом с программой, в `tools\` или `Program Files\7-Zip`) с резервным фолбэком на системный `tar.exe` Windows 11, корректно скачивая и распаковывая релизы `.7z` с GitHub (`xEdit`, `BodySlide`, `Wrye Bash` и др.).
- **Smart Sorter v2 + Skyrim AE (`_resourcepack.esl`):** официальный Creation Club `_resourcepack.esl` добавлен в список базовых мастеров Skyrim AE — убраны ложные предупреждения об отсутствующих мастерах на больших сборках (`OmenRim`).

---

## [1.5.0] — 2026-12-04 ("FORGE": Мастер создания сборок для людей, Tool Hub с автоскачиванием утилит с GitHub, Smart Sorter v2 с графом FormID и замками 🔒, родной Zero-DMCA формат .stratumlist и Turbo VFS v3.1)

### Главный прорыв для создателей сборок и игроков (STRATUM Forge)
- **Мастер «Новая сборка» (`✨`, `POST /api/forge/create`) — человеческий конструктор для ВСЕХ 59+ игр:** выбираешь любую из 59+ игр по 12 архетипам (Skyrim, Fallout 4, Bannerlord, Cyberpunk 2077, Baldur's Gate 3, Palworld, Elden Ring, S.T.A.L.K.E.R. 2 и др.), пишешь название сборки — и STRATUM за секунду создаёт чистый изолированный профиль с отдельными сохранениями, конфигами, безопасными твиками из Tweak Studio и каталогом утилит строго под выбранный движок.
- **Official Tool Hub (`engines/tools_catalog.json` + `GET /api/toolhub/catalog` + `POST /api/toolhub/install`):** **24 официальные open-source утилиты** для всех 12 архетипов движков (`BodySlide & Outfit Studio`, `Pandora Behaviour Engine+`, `xEdit / SSEEdit / FO4Edit`, `Wrye Bash`, `BLSE`, `Harmony`, `ButterLib`, `UIExtenderEx`, `MCM`, `RED4ext`, `Cyber Engine Tweaks`, `TweakXL`, `ArchiveXL`, `BepInEx 5`, `UE4SS`, `ModEngine 2`, `BG3 Script Extender`, `SMAPI`, `REFramework` и др.) скачиваются **напрямую с официальных GitHub Releases авторов** (Zero-DMCA, проверка SHA-256 через Windows CNG, распаковка встроенным `tar.exe`) и в 1 клик **автоматически привязываются** в `stratum_tools.json` (для `.exe`-утилит) либо монтируются верхним VFS-слоем `fork_layer=` (для фреймворков вроде `Harmony` / `BepInEx` / `RED4ext`).
- **STRATUM Smart Sorter v2 (`⇅`, `POST /api/load-order/smart-sort` + `GET/POST /api/load-order/locks`) — умнее и бережнее LOOT для ВСЕХ движков:**
  - Потоково сканирует реальные бинарные **FormID** всех `.esm/.esp/.esl` в Creation Engine, строит направленный граф конфликтов (`Широкий оверхол → Узкий патч`) + семантические группы (ESM → фиксы → база → геймплей → освещение → патчи → `StratumMergedPatch.esp`), а также сортирует `SubModule.xml` в Bannerlord и конфликты файлов в универсальных движках (Cyberpunk, Unreal, Unity, Witcher 3).
  - **Замки порядка (`🔒 loadorder_locks.json`):** закрепляй проверенную базу сборки на замок — сортировщик НИКОГДА не сломает и не перемешает закреплённые моды.
  - **Алгоритм Minimal-Move + Dry-Run Preview:** двигает только то, что реально конфликтует, показывает человеческие причины каждого переноса (RU/EN) до применения и автоматически делает снапшот в Time Machine.
- **Родной Zero-DMCA формат `.stratumlist` (`📦`, `POST /api/stratumlist/compile | inspect | install`) — свой ответ Wabbajack для всех 59+ игр:**
  - Компилирует профиль в один компактный рецепт `.stratumlist` с канонической защитой целостности `manifestSha256` (мгновенно выявляет любую подмену байта), авто-сопоставлением архивов из `downloads_cache` + `meta.ini`, встраиванием авторских конфигов/патчей (до 512 КБ) и сохранением замков `loadorder_locks.json`.
  - **Anti-Rule-11 установка и обновление:** при установке новой версии `.stratumlist` поверх существующего профиля STRATUM обновляет базу сборки, восстанавливает патчи и замки, но **на 100% сохраняет все личные слои `User Fork` и сохранения игрока**!
- **Turbo VFS v3.1 (подтверждённый живой результат `1:01` на OmenRim 4 007 модов):** после живой телеметрии на OmenRim (`1:01` с включённым Windows Defender == `1:01` с отключённым антивирусом — **`0.0 с` штрафа антивируса** против прежних `1:40`, `20 645` запомненных стартовых файлов в `boot_hotset.idx`!), лимиты `kMaxHotEntries` и `kMaxPrewarmTotal` расширены до **`32 768` файлов**, а лишняя широкая `Wave 2` пропускается при наличии обученного hotset (`>= 4 000` файлов).

---

## [1.4.0] — 2026-12-04 (Turbo VFS v3: Async Hyper-Prewarm + SHM v3 Metadata Cache против тормозов Defender без исключений, Catalog v2 на 59 игр по 12 архетипам, STRATUM Tweak Studio и STRATUM Native Conflict Patcher)

### Молниеносный старт без исключений антивируса (Turbo VFS v3: Async Hyper-Prewarm + SHM v3)
- **STRATUM Async Hyper-Prewarm + самообучающийся `boot_hotset.idx`:** решает главную проблему Windows 11 на крупных сборках без единого исключения в антивирусе! Пока однопоточный движок игры (Skyrim SE / Fallout 4 / SKSE / F4SE / Cyberpunk / Bannerlord / UE5 / Unity) инициализирует окно и шейдеры, `StratumRun.exe` мгновенно запускает **12–16 фоновых потоков read-only предпрогрева** (`~2 200` холодных файлов/с — `5 760` файлов за `2.6 с` на OmenRim!), позволяя многопоточному Windows Defender проверить все стартовые файлы **в 11.6× быстрее** и прогреть системный RAM-кэш (открытие игрой падает с `~5.04 мс` до **`0.023 мс/файл` — в 219× быстрее**; в живом тесте на 600 файлах OmenRim вне исключений время упало с `2 767 мс` до **`40 мс`**). На первом запуске прогревается универсальная стартовая волна (`.esm/.esp/.esl/.dll/.ini/.json/.toml/.yaml/.xml/.bsa/.ba2/.archive/.pak/.pex/.hkx`), а `StratumVFS_x64.dll` бесшумно (lock-free, ~5 нс) запоминает реальный порядок стартовых файлов конкретной сборки в `boot_hotset.idx`, ускоряя даже холодный старт после полной перезагрузки Windows.
- **SHM v3 Zero-Syscall Metadata & Directory Cache:** `StratumRun.exe` сохраняет полные метаданные `WIN32_FIND_DATAW` (атрибуты, размеры, даты, точный регистр имён) и дерево прямых потомков всех папок прямо в общую память `SHM v3`. Теперь `NtQueryAttributesFile`, `NtQueryFullAttributesFile` (`99.2%` запросов из RAM!) и объединение `NtQueryDirectoryFile` по **4 007 модам** выполняются **на 100% из RAM за 0 системных вызовов к слоям модов** (`Data\*`: `90.0 мс → 9.38 мс`, `SKSE\Plugins\*`: `4.8 мс → 0.64 мс`).

### Масштабная мульти-движковая архитектура (Catalog v2 — 59 игр / 12 архетипов)
- **Декларативный `engines/catalog.json` v2 (59 игр из коробки, расширение без перекомпиляции C++):** к 5 нативным флагманским адаптерам добавлена поддержка **54 уникальных игр в JSON-каталоге** по 12 архетипам движков:
  - **Creation / Gamebryo:** Fallout 4, Skyrim SE, Starfield, Fallout NV, Fallout 3, Oblivion, Oblivion Remastered, Morrowind, Skyrim VR, Fallout 4 VR.
  - **Unreal Engine 4 / 5:** S.T.A.L.K.E.R. 2, Hogwarts Legacy, Palworld, Manor Lords, Ready or Not, TEKKEN 8, Atomic Heart, Clair Obscur: Expedition 33, Conan Exiles, Deep Rock Galactic.
  - **Unity / BepInEx / Harmony:** Valheim, Subnautica, RimWorld, Hollow Knight, Lethal Company, Risk of Rain 2, Cities: Skylines I & II, Kerbal Space Program, Dyson Sphere Program, Sons Of The Forest, V Rising, Timberborn.
  - **RE Engine (Capcom):** Resident Evil 2/3/4 Remake, Resident Evil Village, Monster Hunter Wilds, Monster Hunter Rise, Dragon's Dogma 2, Devil May Cry 5.
  - **REDengine 3/4, Divinity, TaleWorlds, FromSoftware, Paradox (Clausewitz), CryEngine, MonoGame, Generic:** Cyberpunk 2077, The Witcher 3, Baldur's Gate 3, Divinity: Original Sin 2, Mount & Blade II: Bannerlord, Elden Ring, Sekiro, Dark Souls III, Armored Core VI, Stellaris, Hearts of Iron IV, Crusader Kings III, Kingdom Come: Deliverance I & II, Stardew Valley, No Man's Sky, Factorio, Project Zomboid.
- **Изоляция `%APPDATA%` (`Roaming`) и `AppData\LocalLow`:** профили Unity и FromSoftware теперь автоматически изолируют свои настройки и сохранения без единого лишнего файла в системных папках Windows.
- **Движково-зависимый автодетект утилит и трекер процессов:** `DiscoverProfileVfsTools` и `PollRunningGameProcess` работают строго от активного архетипа и `engines/catalog.json` (`Witcher Script Merger`, `WolvenKit`, `ModEngine 2`, `Smithbox`, `FModel`, `RimPy`/`RimSort`, `BG3 Mod Manager`, `Fluffy Mod Manager`, `xEdit`/`BodySlide`/`Pandora`/`DynDOLOD` и др.).

### Встроенные аналоги ключевых утилит для ВСЕХ движков
- **STRATUM Tweak Studio (`🎛` — встроенный универсальный аналог BethINI для всех движков):**
  - Декларативные JSON-схемы под каждый архетип (`engines/tweaks/creation.json`, `unreal.json`, `redengine.json`, `unity.json`, `generic.json`) с готовыми пресетами в 1 клик, ползунками и тумблерами.
  - Работает строго по изолированным конфигам профиля (INI с сохранением комментариев + Cyberpunk 2077 `UserSettings.json` + Unreal `Engine.ini`/`GameUserSettings.ini` + `BepInEx.cfg`), создаёт снапшот Time Machine и `.stratum.orig`-бэкапы с мгновенным откатом в 1 клик.
- **STRATUM Native Conflict Patcher (`🧩` — универсальный конфликт-патчер на C++20):**
  - **Универсальный 3-way мерджер конфигов для всех 59+ игр:** глубокое слияние объектов `.json` (Cyberpunk, Unity, Stardew, RimWorld, BG3), слияние секций/ключей `.ini`/`.cfg` и блоков `.yaml`/TweakXL, а также детектор конфликтов Unreal `.pak` — спасает непересекающиеся ключи нижележащих модов, которые иначе молча стирались бы перезаписью.
  - **Нативный C++20 бинарный мерджер TES4 для Creation Engine (`StratumMergedPatch.esp`, `ESP-FE` `0x0200`):** потоково сканирует `LVLI` (Leveled Items), `LVLN` (Leveled NPCs), `LVSP` (Leveled Spells) и `FLST` (FormID Lists), объединяет записи всех конфликтующих плагинов с точным ремаппингом канонических FormID и собирает лёгкий `ESP-FE` (0 полных слотов!).
  - Все результаты кладутся строго в неразрушающий слой `mods_patches\_StratumConflictPatch\` с автоподключением и 1-клик откатом (исходные папки модов не меняются ни на байт!).

---

## [1.3.0] — 2026-12-04 (Внешние утилиты в VFS, Drag-and-Drop модов, автосортировка TES4 MAST, 4× параллельный конвейер Nexus-коллекций, −265 МБ RAM, виртуализация списка, криптоподпись OTA ECDSA P-256 и быстрый старт)

### Новые ключевые функции мод-менеджмента
- **1-клик запуск внешних утилит внутри `StratumVFS_x64.dll` (`🛠` в режиме Архитектора):** автоматическое обнаружение `FO4Edit`, `SSEEdit`, `xTESEdit`, `SF1Edit`, `FNVEdit`, `BodySlide x64`, `Outfit Studio`, `Pandora Behaviour Engine+`, `Nemesis`, `DynDOLOD`, `TexGen`, `xLODGen`, `Synthesis`, `Creation Kit`, `Wrye Bash`, `BethINI` в папке игры, `profile\tools` и внутри подключённых VFS-слоёв (с нулевым лишним I/O), добавление любых пользовательских `.exe` с аргументами и чистая CoW-запись всех сгенерированных файлов в `overwrite\Data` с автоматическим обновлением кэша после выхода.
- **Drag-and-Drop порядка модов и быстрый прыжок по приоритету:** плавное перетаскивание модов в виртуальном списке (с сохранением разделения зон `User Fork` / базового пака) + двойной клик по номеру приоритета для мгновенного переноса на позицию `#N`.
- **Детерминированная автосортировка порядка плагинов (`⇅`, `POST /api/load-order/auto-sort`):** парсит реальные бинарные заголовки `TES4` (`MAST` + флаги `0x0001` Master / `0x0200` ESL) для движков Creation Engine (удерживая официальные ESM/DLC/CC наверху, блок мастеров выше `.esp`/ESP-FE, а `StratumTurbo_*.esp` — строго внизу) и `SubModule.xml` для Bannerlord. Перед сортировкой автоматически создаёт бэкап Time Machine и безопасно разрывает циклические зависимости с отчётом о недостающих мастерах.

### Производительность, память и многопоточность
- **−265 МБ оперативной памяти и мгновенный интерфейс на 4 000+ модах:**
  - `VfsAttributionIndex` переведён на компактное однокопийное хранилище с ленивым построением хеш-таблиц только при анализе крашей.
  - Кэш сканов ограничен 2 активными профилями + добавлен по-модовый RAM-кэш + предсериализация JSON-срезов (`/api/layers` на 4 014 модах / 224 086 файлах ускорен с **196 мс до ~7 мс**, холодный скан — почти в 2×).
  - Виртуализация DOM-списка модов (`#modList`), единый делегированный обработчик, `debounce` поиска и `TCP_NODELAY` + однобуферный `send()` в локальном HTTP-бэкенде.
- **Многопоточный конвейер Nexus-коллекций (ускорение в 3–4×):** 4 параллельных воркера загрузки + 2–4 параллельных воркера распаковки, переиспользуемые thread-safe сессии `WinHTTP` (TCP Keep-Alive / TLS reuse), персистентный кэш SHA-256 архивов по `(size, mtime)` (`.sha256_index.json`) и единый атомарный стоп-кран + auth-гейт на `401 / 403 / 429` (0 лишних запросов при неверном токене или лимите).
- **Быстрый сплэш (`5.0 с → 1.6 с`, поддержка `fastStart` / `--no-splash`) и ~0% нагрузки в фоне во время игры:** O(1)-проверка PID запущенной игры по `OpenProcess` + `WaitForSingleObject` вместо постоянного `CreateToolhelp32Snapshot`, замедление телеметрии при скрытом окне (`document.hidden`), zero-copy чтение `g_roDirCache` и `hasDirShmWhiteouts` в `StratumVFS_x64.dll`, предвыделение буфера `SHM v2` в `StratumRun.exe` и безопасная зачистка неиспользуемых секций при сборке (`-ffunction-sections -fdata-sections -Wl,--gc-sections -s`).

### Безопасность и исправления
- **Криптографическая подпись OTA-манифестов Windows CNG ECDSA P-256 (`BCryptVerifySignature`):** клиент проверяет подпись `latest.json` встроенным публичным ключом до применения обновления, блокирует OTA при запущенной игре/`StratumRun.exe` (`HTTP 409`) и выполняет автоматический откат бинарников из `.bak` с уведомлением в UI при сбое копирования.
- **Строгая защита от мутации чужого профиля (`HTTP 404`):** все изменяющие POST-эндпоинты требуют точного совпадения `profileId` без молчаливого отката на первый профиль.
- **Устранён жёсткий локальный путь `7z.exe` в `wabbajack_importer.cpp` и `nexus_client.cpp`:** архиватор теперь ищется относительно `StratumUI.exe` (`7z.exe`, `7za.exe`, `tools\7z.exe`) перед `Program Files\7-Zip` и `tar.exe`.
- **Убраны дублирующиеся кнопки на экране Игрока** при полном сохранении фирменного дизайна STRATUM.

---

## [1.2.20] — 2026-12-03 (Хотфикс дедлока Loader Lock в .NET/BLSE Bannerlord, трекинг процессов BLSE и 1-клик остановка запуска)

### Критический хотфикс `StratumVFS_x64.dll` и управления запуском
- **Устранён дедлок Windows Loader Lock (`apphelp.dll` / `GetProcAddress`) при старте .NET/CLR-игр (Bannerlord `BLSE`):** `RtlDowncaseUnicodeChar` теперь резолвится один раз на старте в `InitializeVfs()` (полностью lock-free `DowncaseUnicodeCharFast`, 0 вызовов `GetProcAddress` внутри перехватчиков!), `InitOverwriteCacheOnce()` перенесён строго **после** `MatchVirtualRoot()` (системные файлы вроде `apphelp.dll` больше не триггерят инициализацию кэша), а лимит полного RAM-кэша базовой директории ограничен `8 192` файлами с мгновенным fallback на depth-1 для крупных корней игр.
- **Корректное отслеживание `Bannerlord.BLSE.Standalone.exe` / `Bannerlord.BLSE.LauncherEx.exe` / `Bannerlord.Native.exe`:** индикатор в интерфейсе теперь сразу переходит из `МОНТАЖ` в `В ИГРЕ` с живым PID и RAM.
- **Кнопка остановки запуска (`POST /api/launch/stop`) + защита от двойного старта:** процессы `StratumRun` и игры обёрнуты в единый Windows Job Object — клик по кнопке в состоянии `МОНТАЖ` или `В ИГРЕ` чисто завершает всё дерево процессов без диспетчера задач.

---

## [1.2.19] — 2026-12-03 (Нативный упаковщик CreateBSA → BA2, неразрушающий Turbo Archive Compiler, диагностика Windows 11 Dev Drive, полный RAM-индекс Base-Dir и GitHub Actions CI)

### Нативный BYOF `.wabbajack`: Stock Game, Root Builder и C++20 `CreateBSA → BTDX v1`
- **Нативная упаковка `CreateBSA` → `BTDX v1` (`GNRL` + `DX10`) в `wabbajack_importer.cpp`:** при установке Stock Game сборок `.wabbajack` ванильные игровые ассеты теперь упаковываются в нативные `.ba2`-архивы напрямую в C++20 (0 утечки десятков тысяч loose-файлов поверх модовых `.ba2` и устранение бесконечной загрузки Новой игры).
- **Авто-определение Stock Game, `selected_profile` из `ModOrganizer.ini` и слои MO2 Root Builder:** точный приоритет модов по `modlist.txt`, сохранность оригинального `plugins.wabbajack_orig.txt`, защита курируемых сборок в `collection_autopilot.cpp` и передача `--steam-appid` / `-forcesteamloader` для Stock Game.
- **4-поточный загрузчик CDN, ленивая распаковка `.BA2`/`.BSA` и встроенный браузер загрузок (`download_browser.cpp`)** с локализацией на все 8 языков.

### Ускорение без единого исключения антивируса (Zero-AV-Exclusion Architecture)
- **Неразрушающий Turbo Archive Compiler (`core/engines/turbo_archive.cpp`):** компилирует выигрывающие loose-ассеты (`.nif`, `.bgsm`, `.bgem`, `.hkx`, `.tri`, `.pex`, `.wav`, `.fuz`, `.xwm` и опционально `.dds`) в нативные `BA2 (BTDX v1)` для Fallout 4 и `BSA (v105)` для Skyrim SE с 56-байтным `ESP-FE` в самом низу `plugins.txt` и мгновенным откатом в 1 клик (папка `mods\` не изменяется ни на байт!).
- **Официальная диагностика Windows 11 Dev Drive (`core/system/storage_perf.cpp`):** zero-privilege детектор томов ReFS с флагом `PERSISTENT_VOLUME_STATE_DEV_VOLUME` (асинхронный Performance Mode Защитника Windows при 100% активной защите, без исключений!) для всех 14 движков прямо в Engine Doctor.
- **Полный RAM-индекс базовой `Data\` + Zero-Copy SHM `hide_file=` в `StratumVFS_x64.dll` и `StratumRun.exe`:** отсекает сотни тысяч промахов `NtCreateFile`/`NtQueryAttributesFile` без обращений к NTFS и поддерживает 150k+ скрытых loose-путей с нулевой задержкой старта.

### Надёжность, тестирование и зрелый Open-Source
- **Новые тесты `T14` (8-поточный стресс-тест гонок VFS) и `T15` (фаззер NT-путей, расширенные пути `\\?\` > 300 символов, Unicode CJK/кириллица, коллизии whiteout)** + новая линейка `Run-TurboAndStorageTests.ps1` (`94/94` автоматических проверок).
- **GitHub Actions CI (`.github/workflows/ci-build.yml`)** с Debug/Release проверкой, прогоном всех 4 тест-сьютов, `SHA256SUMS.txt` и готовностью к подписи **SignPath.io**, а также `SECURITY.md`, `CONTRIBUTING.md`, `THIRD_PARTY_NOTICES.md`, `CODE_SIGNING_POLICY.md`, `docs/BENCHMARKS.md` и шаблоны Issues.

---

## [1.2.18] — 2026-12-03 (Синхронизация открытого исходного кода GNU AGPLv3, универсальный мигратор MO2/Vortex без привязки к именам сборок и быстрые ссылки GitHub / Support в Настройках)

### Чистая open-source архитектура (GNU AGPLv3) и универсальный импорт
- **Полная синхронизация релизных бинарников с публичным репозиторием `Stratum-Core-Dev/stratum` (GNU AGPLv3):** `StratumUI.exe` собран из обобщённой кодовой базы без каких-либо жёстко заданных имён сторонних сборок.
- **Универсальное сканирование портативных MO2/USVFS-сборок (`migrator.cpp` / `engine_adapter.cpp` / `collection_autopilot.cpp`):** динамическое обнаружение каталогов `\MO\`, `\Storage\<Имя>\` и `\InstalledProfiles\<Имя>\Storage\<Имя>\`, универсальная нормализация префикса сейвов `__*` и перенос живых конфигов `Runtime\*\State\Documents` для всех 14 движков.
- **Ссылки `GitHub (AGPLv3)` и `☕ Поддержать` в подвале Настроек (8 языков):** быстрый переход к исходному коду и добровольной поддержке проекта (все локальные функции STRATUM навсегда бесплатны).

---

## [1.2.17] — 2026-12-03 (Turbo VFS v2: RAM-кэш каталогов, 0-syscall фильтр Overwrite, многопоточный индексатор StratumRun и кэш Pre-Launch для мега-сборок на 4 000+ модов)

### Турбо-оптимизация VFS v2 (протестировано на Skyrim SE с 4 007 модами / 214 078 файлами / 1 071 плагином)
- **RAM-кэш неизменных read-only каталогов (`g_roDirCache`) в `StratumVFS_x64.dll`:** повторные вызовы `FindFirstFileW("Data\\*")` от движка и SKSE/F4SE-плагинов (SPID, KID, BOS, SkyPatcher, OAR, EngineFixes и др.) больше не переоткрывают тысячи папок на диске — ускорение повторного сканирования `Data\` на 4 007 модах с **`241 мс` до `< 1 мс`** (поверх живого `overwrite` и живых whiteout-масок). Плюс убран 64-КБ heap-alloc на каждый обход папки (`thread_local` буфер).
- **Zero-Syscall фильтр Overwrite + снятие 3 из 4 лишних системных вызовов на каждый файл:**
  - Для неизолированных корневых слоёв (`Data`, корень игры) `StratumVFS_x64.dll` держит лёгкий in-memory индекс файлов в `overwrite` — на пустом/редком `overwrite` полностью убираются сотни тысяч лишних `NtQueryAttributesFile` на диск (с автоматическим сбросом в родительском процессе при спавне дочерних процессов, 100% безопасность CoW!).
  - В `FindWinningPhysical`, `Hook_NtCreateFile` и `Hook_NtOpenFile` убраны двойные `NtPathExists` вокруг каждого `NtCreateFile` (признак папки берётся напрямую из SHM-флага `INDEX_FLAG_IS_DIR`), а в `IsWhiteout` и `NormalizeNtPath` добавлены быстрые пути без блокировок и лишних аллокаций.
- **Многопоточная индексация слоёв в `StratumRun.exe`:** `BuildRootIndex` распараллелен на все ядра CPU (до 12 потоков) с детерминированным слиянием в точном порядке приоритетов — ускорение индексации 4 007 модов / 214 078 файлов в 2–4 раза.
- **Кэш Pre-Flight / Engine Doctor по `mtime` в `POST /api/launch`:** при повторном запуске неизменённого профиля больше не тратятся секунды на повторные проходы по всем 4 007 папкам до старта игры.

---

## [1.2.16] — 2026-12-03 (Универсальное копирование конфигов профиля для всех 14 движков, авто-подхват живых конфигов сборок Runtime и кнопки «📂 Конфиги профиля» / «🔄 Подтянуть с ПК»)

### Изолированные конфиги для всех 14 движков (не только Creation Engine)
- **Универсальный перенос пользовательских настроек в изолированную папку профиля (`SeedIsolatedProfileConfigsFromStratum`):** при создании нового профиля или миграции из MO2 / Vortex для любого из 14 поддерживаемых движков (Fallout 4, Skyrim SE, Starfield, Fallout NV, Cyberpunk 2077 `UserSettings.json`, The Witcher 3 `user.settings`, Baldur's Gate 3 `graphicSettings.lsx`, S.T.A.L.K.E.R. 2 / Hogwarts Legacy / Oblivion Remastered `GameUserSettings.ini`, Bannerlord, KCD2, Elden Ring, Stardew Valley) STRATUM автоматически копирует существующие конфиги экрана, графики и управления (`.ini`, `.json`, `.cfg`, `.xml`, `.lsx`, `.settings`, `.toml`, до 2 МБ) из системных папок (`Documents`, `%LOCALAPPDATA%`, `Saved Games`) в собственную изолированную директорию профиля — строго пропуская сохранения, кэши, дампы и файлы порядка загрузки.
- **Авто-синхронизация живых конфигов `Runtime\*\State\Documents` при импорте портативных MO2/USVFS-сборок:** при переносе сборок с разделением на `Storage\` и `Runtime\` STRATUM теперь подтягивает актуальные живые INI из `Runtime\*\State\Documents\` перед нормализацией `sLocalSavePath=Saves\`.
- **Кнопки `📂 Конфиги профиля` и `🔄 Подтянуть с ПК` в «Экран и графика» (`POST /api/profile/sync-host-configs`):** даже в уже созданном или импортированном профиле можно в 1 клик открыть изолированную папку конфигов текущего движка или заново подтянуть настройки с ПК / из `Runtime\` сборки (без потери сейвов).
- **Доказательство изоляции `[DOCS_HIT]` в `StratumVFS_x64.dll` и диагностика для всех 14 движков:** VFS логирует по одной строке `[DOCS_HIT]` на каждый уникальный конфиг, перенаправленный в изолированный профиль, а `displayDebug` и `docsHits` теперь собираются для всех движков.
- **Исправление пути Документов в BannerlordAdapter:** переведён на системный `ResolveDocumentsDirW()` (полная поддержка русской Windows и `OneDrive\Документы`).

---

## [1.2.15] — 2026-12-02 (Асинхронная фиксация окна SWP_ASYNCWINDOWPOS через F4SE, авто-синхронизация HighFPSPhysicsFix.ini и фикс галки фиксации экрана)

### Исправления экрана и запуска через F4SE (300+ модов / ENB / DLSS)
- **Исправлено зависание рантайм-фиксатора окна (`--lock-borderless`) при запуске через `f4se_loader.exe`:** `SetWindowPos` в `StratumRun.exe` переведён на асинхронный флаг `SWP_ASYNCWINDOWPOS` с увеличенным числом повторных проверок — больше не блокируется, пока `Fallout4.exe` компилирует шейдеры ENB и загружает 300+ модов, и мгновенно снимает белую рамку и ставит окно ровно в `(0, 0) — (W, H)`.
- **Авто-синхронизация `HighFPSPhysicsFix.ini` в `overwrite\Data\F4SE\Plugins\` (без изменения оригинальных слоёв сборки):** если в профиле активен мод High FPS Physics Fix, STRATUM неразрушающе синхронизирует в `overwrite` нативные параметры `Fullscreen`, `Borderless`, `Resolution`, `BorderlessUpscale`, `AutoCenter=false`, `OffsetX=0`, `OffsetY=0`, чтобы сам плагин F4SE жёстко открывал игру без рамки в `(0, 0)` ещё до создания SwapChain.
- **Исправлена галочка `📌 Зафиксировать окно без рамки` в UI:** при включении галочки режим экрана автоматически переключается на «Без рамки» (ранее при сохранении с выбранным «В окне» галка могла молча сброситься).
- **Чистый лог VFS без спама `nvngx_update.exe`:** `StratumVFS_x64.dll` больше не инжектится в служебные фоновые процессы драйвера NVIDIA DLSS (`nvngx_update.exe`), ускоряя старт сборок с Upscaling.dll, а в диагностические отчёты добавлен раздел `displayDebug` (мониторы, активные INI, `[STRATUM_DISPLAY_LOCK]`).

---

## [1.2.14] — 2026-12-02 (Кнопка «📌 Зафиксировать экран», 1-клик «💾 Сохранения», фикс кириллицы OneDrive\Документы и сброс оффсетов INI)

### Экран без рамки и рантайм-фиксация окна
- **Кнопка `📌 Зафиксировать экран` в «Экран и графика» + галочка фиксации без рамки (`--lock-borderless` в `StratumRun.exe`):**
  - В 1 клик выставляет нативное физическое разрешение монитора, режим «Без рамки» и сбрасывает `iLocation X=0` / `iLocation Y=0` не только в `Fallout4Prefs.ini`, но и в `Fallout4Custom.ini` / `Fallout4.ini` (устраняя сдвиг окна вроде `iLocation X=-93` из сторонних профилей), а также чистит UTF-8 BOM и конфликтующие ключи в `HighFPSPhysicsFix.ini`.
  - Во время запуска игры `StratumRun.exe` автоматически включает `HIGHDPIAWARE` для игры (исправляя масштабирование 125–150% на ноутбуках и телевизорах) и принудительно убирает белую рамку окна (`WS_CAPTION`/`WS_BORDER`), фиксируя окно игры ровно по границам экрана `(0, 0) — (W, H)`.
- **Полная совместимость с русской Windows (`OneDrive\Документы`):**
  - В `StratumVFS_x64.dll` и `StratumRun.exe` функция `ToLowerW` переведена на системный `ntdll!RtlDowncaseUnicodeChar` вместо `std::towlower` (который в локали `"C"` не приводил кириллицу к нижнему регистру).
  - Парсер профилей, INI-редактор, клонирование и Clean Save Shield теперь корректно определяют русскоязычную папку `Документы\My Games\...`.

### Сохранения в 1 клик (`💾 Сохранения`)
- **Кнопка `💾 Сохранения` добавлена в верхнюю панель режима Игрока и на тулбар Архитектора:** в 1 клик создаёт и открывает точную изолированную папку сохранений текущего профиля (`<Профиль>\profile\Documents\Saves`), куда достаточно закинуть `.fos` и `.f4se`.
- **Авто-нормализация `sLocalSavePath` для профилей из MO2 и портативных сборок:** при импорте, запуске или открытии папки сохранений STRATUM автоматически переводит внешние изолированные пути (`__MO_Saves\`, `__*\`) на стандартный `Saves\` с безопасным переносом уже существующих сейвов.

---

## [1.2.13] — 2026-12-02 (Прокрутка режима Игрока на ноутбуках/ТВ, быстрая кнопка «Экран и графика» вверху и авто-Borderless для чистых профилей)

### Интерфейс и настройки экрана
- **Вертикальная прокрутка (ползунок) в режиме Игрока (`.player-hero`), Pack Studio и модальных окнах (`Экран и графика`, `User Fork`):** на ноутбуках и телевизорах с масштабированием DPI 125–150% нижние кнопки и настройки больше никогда не обрезаются за экраном.
- **Кнопка `🖥 Экран и графика` добавлена прямо в верхнюю панель «Папка игры»** (рядом со «Сменить папку») — доступна мгновенно без прокрутки.
- **Авто-настройка Borderless Fullscreen (без белой рамки окна) для новых пустых профилей Bethesda:** если в профиле ещё нет `Fallout4Prefs.ini`, STRATUM автоматически создаёт его с нативным разрешением монитора (`bBorderless=1`, `bFull Screen=0`, `bTopMostWindow=0`, `bMaximizeWindow=0`, `iLocation X/Y=0`), не трогая уже существующие INI импортированных сборок.

---

## [1.2.12] — 2026-12-02 (Уборка тарифных карточек из Настроек на время Открытой беты)

### Интерфейс и локализация (8 языков)
- **Убрана вкладка с тарифными карточками (`CORE / PRO / STUDIO`) из окна «Настройки платформы»:** оставлены только 4 рабочие вкладки (`Язык и интерфейс`, `Ядро VFS`, `StratumPack и CAS`, `Пути и диагностика`).
- **Обновлена подпись версии в подвале Настроек** на всех 8 языках (`STRATUM {{ver}} • Открытая бета` вместо упоминаний тарифа `$0`).

---

## [1.2.11] — 2026-12-02 (5-байтовый бесконфликтный chain-hook в X64DetourEngine — полное исправление совместимости с репаками CODEX/RUNE и антивирусными хуками ntdll)

### Критическое исправление ядра `StratumVFS_x64.dll`
- **Безопасное цепочечное перехватывание 5-байтовых `E9` и 2-байтовых `EB` хуков в `ntdll.dll` (`X64DetourEngine::InstallChainJumpHook`):**
  - Эмуляторы Steam в репаках (CODEX `steam_api64.dll` и др.), а также антивирусы/оверлеи (Kaspersky, ESET, Bitdefender, MinHook) ставят 5-байтовый `E9 rel32` на первые 5 байт `NtCreateFile`/`NtOpenFile`/`NtQueryDirectoryFile`/`NtQueryAttributesFile`/`NtQueryFullAttributesFile`, а их трамплин возвращается на `src + 8` (продолжение системного вызова `ntdll`).
  - Ранее `InstallChainJumpHook` записывал поверх такого `E9` 14-байтовый `FF 25`, затирая байты `[8..13]` — из-за чего репак-версия `Fallout4.exe` (и любые процессы с 5-байтовыми AV-хуками) падала с `0xC0000005` / `0xC0000409` или зависала на старте на `192 MB` ОЗУ даже с пустым профилем.
  - Теперь при обнаружении `E9`/`EB` `X64DetourEngine` выделяет W^X-трамплин-ретранслятор в пределах `±2 ГБ` от `ntdll` и патчит **строго 5 байт** (`[0..4]`), оставляя байты `[5..23]` на 100% нетронутыми. Чистые `ntdll`-стабы (лицензионный Steam/GOG/Epic на всех 14 движках) работают по прежней быстрой ветке без изменений.

---

## [1.2.10] — 2026-12-02 (Бесшовный APC-инжект StratumVFS через QueueUserAPC в NtResumeThread — полное устранение дедлока LdrpLoaderLock на Windows 11 26300)

### Критическое исправление ядра `StratumVFS_x64.dll`
- **Перевод дочернего инжекта (`f4se_loader` → `Fallout4.exe`, `skse64_loader` → `SkyrimSE.exe`) с `CreateRemoteThread` на нативный `QueueUserAPC(LoadLibraryW)` в `Hook_NtResumeThread`:**
  - Полностью устраняет 15-секундный дедлок `LdrpLoaderLock` (`CHILD_INJECT status=TIMEOUT`) и зависание `Fallout4.exe` на 194 МБ на Windows 11 26300.
  - Не создаёт лишних удалённых потоков (нулевой конфликт с антивирусами и Защитником Windows) и гарантированно подключает `StratumVFS_x64.dll` на главном потоке игры через `NtContinue(..., TestAlert=TRUE)` ещё до первой инструкции `WinMain`.

---

## [1.2.9] — 2026-12-02 (Встроенный VEH-перехватчик фатальных исключений и телеметрия завершения процессов в StratumVFS / StratumRun)

### Диагностика вылетов на старте игры
- **Vectored Exception Logger в `StratumVFS_x64.dll`:** перехватывает фатальные исключения (`0xC0000005`, `0xC0000409`, `0xC0000142`, `0xC0000374` и др.) прямо на старте игры и записывает точный код исключения, имя DLL + смещение и 12 кадров стека в `vfs.log` (и в 🐞-отчёт).
- **Логирование жизненного цикла `FIRST_OPEN`, `DETACH` и `[STRATUM_RUN_END]`** (`targetExit`, `jobAssigned`, `elapsedMs`) в `StratumRun.exe` и `StratumVFS_x64.dll`.

---

## [1.2.8] — 2026-12-02 (Отложенный инжект StratumVFS в NtResumeThread для F4SE/SKSE64 — исправление конфликта «CreateRemoteThread (5)» и «runtime started outside f4se_loader»)

### Критическое исправление ядра `StratumVFS_x64.dll`
- **Отложенный инжект `StratumVFS_x64.dll` в момент `NtResumeThread` для дочерних процессов с `CREATE_SUSPENDED` (`f4se_loader.exe`, `skse64_loader.exe`, `sfse_loader.exe`):**
  - Ранее `StratumVFS_x64.dll` инжектился в `Fallout4.exe` сразу в `CreateProcessInternalW`, до инжекта самого `f4se_loader.exe`, что вызывало ранний `LdrpInitializeProcess`, смещение `hookBase` и конфликт с `f4se_loader` (`CreateRemoteThread failed (5)` без админа и `WARNING: something has started the runtime outside of f4se_loader's control` с админом).
  - Теперь `f4se_loader.exe` получает 100% нетронутый `Fallout4.exe`, спокойно ставит `f4se_1_10_163.dll`, а `StratumVFS_x64.dll` цепляется ровно в момент вызова `NtResumeThread` — за микросекунду до старта `WinMain` игры.
- **Точное определение лицензионного Steam vs Repack** (`\steamapps\common\` + исключение репаков `steam_emu.ini`/`.cdx`/`rune.ini`/`flt.ini`) и добавление `f4se.log` + `LOAD_SHM_FAIL` в диагностику 🐞.

---

## [1.2.7] — 2026-12-02 (Фикс запуска Steam-версий Fallout 4 / Skyrim SE через F4SE/SKSE64 в VFS + поддержка OneDrive Documents + авто-импорт портативных MO2-папок)

### Критические исправления запуска Steam-игр и VFS
- **Steam-контекст и `-forcesteamloader` для F4SE / SKSE64 (устранены `Couldn't inject DLL.` и тихий выход на 4-й секунде на лицензионном Steam):**
  - При запуске `f4se_loader.exe` / `skse64_loader.exe` на Steam-версии игры STRATUM теперь автоматически передаёт `-forcesteamloader`, выставляет переменные среды `SteamAppId` / `SteamGameId` и проецирует виртуальный `steam_appid.txt` в корень игры без единой записи в реальную папку Steam.
- **Поддержка OneDrive / перенесённой папки «Документы» (`CSIDL_PERSONAL`):**
  - Новые профили используют реальный путь Windows `Documents`, а `StratumRun.exe` на лету зеркалирует старые профили на `OneDrive\Documents`, чтобы настройки разрешения (`Fallout4Prefs.ini`), сейвы и логи F4SE всегда попадали в изолированный профиль.
- **Универсальный импорт портативных MO2/USVFS-папок без `ModOrganizer.ini`:**
  - Кнопка `📥 Импорт MO2` теперь сама распознаёт вложенные папки `\MO\`, `\Storage\<Pack>\`, `\InstalledProfiles\<Pack>\Storage\<Pack>\` и любые каталоги с `mods/` + `profiles/` даже без `ModOrganizer.ini`, а также переносит `archives.txt`.
- **Улучшенная диагностика и удобство:**
  - В `StratumVFS_x64.dll` добавлено безусловное логирование результата дочернего инжекта (`CHILD_INJECT status=... err=...`), в 🐞-диагностику добавлен обезличенный хвост `f4se_loader.log`, а в режим **Мастер** вынесена быстрая кнопка **🖥 Экран и графика**.

---

## [1.2.6] — 2026-12-02 (Полная локализация OTA-обновлений, блока диска, Engine Doctor и Wabbajack на все 8 языков + верстка названия GPU)

### Исправления и локализация (8 языков: RU / EN / DE / PL / FR / ES / ZH-CN / JA)
- **Полный 8-язычный перевод всех оставшихся кнопок и диалогов (`651` ключ в 100% паритете):**
  - Переведены кнопка **«Проверить обновления»** в настройках, верхняя OTA-плашка, вся модалка OTA-обновления (заголовок, статусы загрузки/SHA-256/перезапуска, кнопка «Обновить сейчас» и предупреждение о сохранности модов/сейвов).
  - Переведены панель диска профиля (**На диске / Моды / Сейвы / Очистить архивы / Клон 0 МБ**), кнопки **Engine Doctor** (`Авто-фикс через VFS`, `Сброс BA2`), карточка **Wabbajack** (описание, кнопки обзора/разбора/установки/прогресса), вкладка **Лицензия и бета**, статусы сайдбара и единицы `GB`/`TB`.
  - Все динамические блоки теперь мгновенно перерисовываются при переключении языка без перезапуска окна.
- **Исправлена ширина бейджа видеокарты в мониторе железа:** название модели (`RTX 4070` и др.) больше не обрезается многоточием (`RTX...`).

---

## [1.2.5] — 2026-12-02 (Критическая оптимизация GPU: снижение нагрузки WebView2 с ~50% до ~0–1% + авто-пауза при запущенной игре)

### Исправления производительности
- **Устранена лишняя нагрузка на видеокарту в простое (с ~40–50% GPU до ~0–1% GPU):**
  - Отключена полноэкранная перерисовка масок `background-position` + `filter: blur(8px)` по периметру окна и вращающийся `filter: blur(42px)` в 3D VFS — сохранив полностью тот же неоновый визуальный стиль со статичными градиентами (`0%` GPU на кадр).
  - Живая волна монитора железа (`#hwWaveCanvas`) переведена с 144Hz `requestAnimationFrame` + `ctx.shadowBlur` на экономичный 9 FPS-отрисовщик без blur-шейдеров, плюс добавлена автоматическая полная пауза всех анимаций при сворачивании окна или запуске игры (`body.game-running` → `0%` GPU во время игры).

---

## [1.2.4] — 2026-12-02 (Мультиязычный установщик STRATUM-Setup с экраном приветствия на 8 языках и контрастным тёмным UI)

### Улучшения установщика `STRATUM-Setup-1.2.4-x64.exe`
- **Экран приветствия и выбора языка (шаг 1 → шаг 2):**
  - При запуске установщика теперь сначала открывается экран приветствия с мгновенным выбором любого из **8 языков** (`English`, `Русский`, `Deutsch`, `Polski`, `Français`, `Español`, `简体中文`, `日本語`).
  - Выбранный язык мгновенно переводит весь установщик и автоматически сохраняется в `stratum.settings.json`, чтобы сам STRATUM сразу открылся на нужном языке.
- **Полностью кастомная тёмная отрисовка Win32 GDI (Owner-Draw):**
  - Устранена системная проблема Windows Visual Styles с чёрным текстом чекбоксов на тёмном фоне: все галочки и кнопки (включая золотую кнопку «Установить STRATUM» с запасом по ширине) рисуются нативным GDI с высоким контрастом (`RGB(242, 247, 255)`).

---

## [1.2.3] — 2026-12-02 (Живой мониторинг железа: CPU, RAM, GPU 3D и видеопамять VRAM в ГБ и % с реактивной анимацией)

### Новые возможности
- **Нативный C++20 монитор железа (`core/system/hw_monitor.cpp` — DXGI + Windows PDH, 0 внешних DLL):**
  - В реальном времени показывает точное потребление **видеопамяти VRAM в ГБ и процентах** (`например 4.2/12 ГБ · 35%`, включая запущенную игру, по точному LUID дискретной видеокарты через `DXGI` + локале-независимый `PdhAddEnglishCounterW`), загрузку **GPU 3D (%)**, **CPU (%)** и **RAM (ГБ и %)**.
  - Компактная живая панель **«СИСТЕМА / HARDWARE»** в левом сайдбаре с **реактивной волновой анимацией (Canvas)** и динамической цветовой индикацией (спокойный циан → янтарный при 65%+ → горячий пульс при 85%+), видимая и в режиме **ИГРОК**, и в режиме **МАСТЕР**.
  - Все 8 локалей обновлены (`595` ключей в 100% паритете).
- **Публикация установщика `STRATUM-Setup-1.2.3-x64.exe` напрямую в Cloudflare R2 (`api.stratum-core.com`):**
  - `latest.json` теперь отдаёт ссылки и SHA-256 сразу и на установщик `.exe`, и на портативный `.zip` для прямой раздачи на `stratum-core.com`.

---

## [1.2.2] — 2026-12-02 (Прозрачная Zero-PII диагностика, превью JSON до отправки и локализация окна 🐞 на все 8 языков)

### Приватность и точная диагностика ошибок самого STRATUM
- **0% фоновой телеметрии + прозрачный JSON-предпросмотр (`POST /api/feedback/preview`):**
  - В окне обратной связи 🐞 появилась кнопка **«👁 Показать, что именно отправится (JSON)»** — можно локально посмотреть точный обезличенный пакет перед отправкой.
  - Добавлена чёткая плашка приватности в окне 🐞 и в «Настройки → Основные»: STRATUM не собирает фоновую телеметрию, личные файлы, сейвы, пароли или IP; форма предназначена только для ошибок самого STRATUM.
  - Окно обратной связи полностью переведено на все 8 языков (`592` ключа в 100% паритете), категория `📦 Сборка` переименована в `📦 Коллекции / Автопилот`.
- **Усиленная очистка секретов + 4 высокоинформативных Zero-PII поля диагностики:**
  - Санитайзер `SanitizeDiagnosticText` теперь автоматически вырезает не только API-ключ Nexus и имя пользователя Windows, но и любые OAuth 2.0 `Bearer`-токены (`<REDACTED_TOKEN>`).
  - В диагностику тикета (только при включённой галочке) добавлены: точная версия **Windows (`RtlGetVersion`)**, режим интерфейса (`uiMode`, `activeView`) и способ входа в Nexus (`oauth`/`apikey`/`none`), 4 счётчика **Engine Doctor** (`Full ESP`, `ESL`, `Main BA2`, `Tex BA2`, `MaxStdIO`), кольцевой буфер последних 10 внутренних ошибок STRATUM (`recentAppErrors` — запуск `StratumRun`, Автопилот, OTA, OAuth2, Wabbajack, Переводы, Engine Doctor) и до 5 неперехваченных ошибок интерфейса (`recentJsErrors`).

---

## [1.2.1] — 2026-12-02 (Понятная диагностика F4SE/SKSE на всех 8 языках + OAuth2 Bearer для автоустановки SE)

### Исправления и улучшения
- **Кристально понятные сообщения Pre-Flight Guard (F4SE / SKSE / RED4ext) на всех 8 языках (`564` ключа):**
  - В баннере совместимости теперь чётко указывается **где именно** найден Script Extender (*в слое этого профиля* vs *в папке игры*), какая **реальная версия `.exe`** сейчас в выбранной папке игры (например `v1.10.984.0`) и на кнопке прямо написано: **«⚡ Установить F4SE под 1.10.984.0»**.
  - Убрана устаревшая захардкоженная подпись `(1.10.163)` в шапке профиля — теперь всегда отображается живая версия `Fallout4.exe` из выбранной папки игры.
  - Переведены все сообщения проверки совместимости на все 8 языков (`ru`, `en`, `de`, `fr`, `es`, `pl`, `ja`, `zh-CN`).
- **Поддержка `Authorization: Bearer` (OAuth 2.0) в автоустановщике Script Extender (`runtime_guard.cpp`):**
  - Запрос списка версий F4SE/SKSE/RED4ext на Nexus теперь работает как с личным API-ключом, так и с OAuth 2.0 Bearer-токеном.

---

## [1.2.0] — 2026-12-02 (Умная установка, Мастер первого запуска, настраиваемые пути и Простой режим «ИГРОК»)

### Понятный старт для новичков, свободный выбор дисков и фирменный установщик
- **Фирменный установщик `STRATUM-Setup-1.2.0-x64.exe` (100% Clean-Room C++20 Win32):**
  - Не требует прав администратора (`%LOCALAPPDATA%\STRATUM`), сам предлагает самый просторный несистемный диск для сборок и загрузок (`D:\STRATUM_Data`), проверяет Edge WebView2, создаёт ярлыки на Рабочем столе и в меню «Пуск» и не затрагивает старые профили/сейвы при обновлении (Windows Defender: 0 угроз).
- **3-шаговый Мастер первого запуска (30 секунд):**
  - **Шаг 1:** выбор языка и диска для хранения сборок (`profilesDir`) и кэша загрузок (`casCacheDir`) в 1 клик (с показом свободного места на каждом диске).
  - **Шаг 2:** список найденных игр (**Steam + GOG + Epic Games** + любые пользовательские папки с главным `.exe`) и кнопка **«📂 Указать папку с .exe»**.
  - **Шаг 3:** выбор режима (**«🎮 Простой режим (ИГРОК)»** по умолчанию или **«⚙ Режим мастера»**) и быстрый переход к коллекциям Nexus, импорту из MO2/Vortex или на Главную.
- **Полностью редактируемые пути в Настройках и на Главной:**
  - Новые API `/api/storage/drives`, `/api/storage/paths`, `/api/games/set-path`, `/api/profiles/set-game-dir`, `/api/system/pick-folder` и `/api/onboarding/complete`.
  - В «Настройки → Пути» и прямо на Главной можно в 1 клик сменить папку сборок, папку кэша загрузок и папку игры активного профиля (с проверкой `.exe` и сохранением всех модов/сейвов).
- **Упрощённый режим «ИГРОК» + живая сводка в левой панели:**
  - В простом режиме слева остаются только 4 понятных раздела (Главная, Коллекции Nexus, Переводы, Мои игры); все профи-инструменты открываются в 1 клик кнопкой «МАСТЕР».
  - Декоративная область слева (`STRATUM MONOLITH`) превращена в живую **«Сводку профиля»** (активная игра, моды, свободное место на диске, статус Nexus и кнопка запуска мастера настройки).
  - Все 8 локалей обновлены (`542` ключа в 100% паритете).

---

## [1.1.6] — 2026-12-02 (Nexus Mods OAuth 2.0 + PKCE `S256` Clean-Room Framework + Dual Bearer/API-Key Auth)

### Нативная авторизация Nexus Mods через OAuth 2.0 + PKCE (`S256`) (100% Clean-Room C++20)
- **Полный фреймворк OAuth 2.0 + PKCE (`RFC 7636`, `code_challenge_method=S256`) без внешних библиотек:**
  - Реализованы криптографическая генерация `code_verifier`, вычисление `S256` `code_challenge` и CSRF `state` через системный Windows CNG (`bcrypt.dll`), а также декодирование JWT-профиля (`user.id`, `user.username`, `membership_roles`) и автоматическое обновление токена (`grant_type=refresh_token`) в `core/nexus/nexus_client.cpp`.
  - Добавлен временный локальный loopback-слушатель (`http://127.0.0.1:41955/oauth/callback`) с защитой от CSRF (`state`), обменом `authorization_code` на `access_token` / `refresh_token` и тёмной HTML-страницей подтверждения.
  - Все запросы к Nexus REST API v1 и GraphQL v2 (включая `translation_engine.cpp`) теперь прозрачно поддерживают как **`Authorization: Bearer <jwt>`** (OAuth 2.0), так и классический `apikey` (обратная совместимость для текущих пользователей), отправляя актуальный заголовок `Application-Version: 1.1.6`.
  - В интерфейсе вкладки «Коллекции Nexus» добавлена кнопка входа **«🔐 Войти через Nexus (OAuth 2.0)»**, статус ожидания и полная локализация на всех 8 языках (`492` ключа).
  - Добавлен сквозной автотест **`N9`** (`Run-NexusCollectionsTests.ps1`), проверяющий криптографический PKCE `S256`, loopback-коллбэк, JWT-клеймы, заголовок `Authorization: Bearer` и автообновление просроченного токена через `refresh_token`.

---

## [1.1.5] — 2026-12-02 (Security & AV Hardening: Strict `W^X` Zero-RWX Trampolines + Kaspersky/ESET/Bitdefender `E9`/`FF 25` & Intel CET `ENDBR64` Hook Chaining)

### Усиление безопасности и совместимости `StratumVFS_x64.dll` с антивирусами
- **Строгий `W^X` (0 страниц `PAGE_EXECUTE_READWRITE` в `x64_detour.cpp`):**
  - Все трамплины `StratumVFS_x64.dll` теперь выделяются строго как `PAGE_READWRITE`, заполняются и **до установки хука** переводятся в `PAGE_EXECUTE_READ` (`RX`) с `FlushInstructionCache`. В памяти игрового процесса больше нет ни одной `RWX`-страницы трамплина — это устраняет эвристические срабатывания Kaspersky, ESET, Bitdefender и Windows Exploit Guard.
- **Мирная цепочка хуков поверх чужих антивирусов и поддержка Win11 CET (`ENDBR64`):**
  - Если антивирус (Kaspersky / ESET / Bitdefender) уже перехватил `ntdll!NtCreateFile` через `E9 rel32`, hotpatch `EB rel8` или 14-байтный `FF 25 [rip+0]`, `X64DetourEngine` теперь аккуратно встаёт в цепочку перед его перехватчиком, **не затрагивая память DLL антивируса**.
  - В декодер `DecodeX64InsnLen` добавлена поддержка инструкций Intel CET `ENDBR64` / `ENDBR32` (`F3 0F 1E FA` / `FB`), `SYSCALL`, `RDTSC` и `INT`.
  - Добавлен аппаратный живой тест `T7f` (`StratumTests.exe --detour-selftest`), проверяющий `VirtualQuery == PAGE_EXECUTE_READ` и реальное выполнение цепочек `E9`, `FF 25` и `ENDBR64`.

---

## [1.1.4] — 2026-12-02 (Hotfix: Deleted/Wastebinned Nexus Mod `HTTP 403` Resilient Skip)

### Исправление ложной остановки загрузки коллекций (`nexus_premium_required` на удалённых модах)
- **Умное разделение `HTTP 403` от Nexus Mods API (`nexus_client.cpp` + `ui_backend.cpp`):**
  - Выявлена особенность Nexus Mods API: для модов, удалённых автором в корзину (`status=wastebinned`, например `Hot Magazines Replacer - DELETED #54985` в коллекции *Vault Boy 101 NG v3.0*), эндпоинт `/download_link.json` возвращает **`HTTP 403 Forbidden` с пустым телом ответа** даже при активной подписке **Nexus Premium**.
  - Ранее любой `HTTP 403` ошибочно считался `nexus_premium_required` и прерывал загрузку всей коллекции (или переводов).
  - Теперь STRATUM проверяет статус `is_premium` аккаунта и тело ответа `HTTP 403`: для владельцев Premium (и при пустом/удалённом ответе `mod_unavailable_403`) такой удалённый мод аккуратно заносится в список предупреждений и **пропускается**, а все остальные моды коллекции и Автопилот устанавливаются до 100% без прерывания! Защита от спама ретраев на реальном отсутствии Premium / 401 / 429 сохранена полностью.

---

## [1.1.3] — 2026-12-02 (Exterior Terrain Cell / `WRLD -> OFST` & `CellOffsets` Auto-Heal — 100% Clean-Room C++20)

### Критическое исправление пропажи квадратов земли и падения под карту в воду (`+10 РАД`)
- **Полная защита таблиц смещений экстерьерных ячеек (`WRLD -> OFST`) и `PRP` / `Previs` / `FOLIP` в `_StratumStringForwarder`:**
  - Найдена точная бинарная причина провала сквозь землю после выхода из Убежища 111 / Сэнкчуари:
    1) Плагины мирового ландшафта и прекомбайнов **`ppf.esm`** и **`prp.esp`** (`Previsibines Repair Pack`) содержат внутри записи `WRLD` предрассчитанную таблицу абсолютных файловых смещений **`OFST`** (`148 996` байт для Содружества `0x0000003C`). При пробросе русских названий ячеек `_StratumStringForwarder` распаковывал сжатые `CELL`-записи, сдвигая смещения внутри `ppf.esm` и `prp.esp` на `+2.73 МБ`, но оставлял старую подзапись `OFST`, которой доверяли `Fallout4.exe` и `CellOffsetGeneratorF4SE`. При подгрузке уличного квадрата движок прыгал по старому смещению `OFST` мимо заголовка `CELL`, из-за чего геометрия земли (`LAND` + коллизия Havok) не загружалась, и персонаж проваливался в подземную плоскость радиоактивной воды (`Z=0`, `+10 РАД`).
    2) Теперь `_StratumStringForwarder`:
       - **Никогда не переписывает** геометрийные/оптимизационные плагины прекомбайнов и LOD (`ppf.esm`, `prp.esp`, `*Previs*`, `*PRP*`, `FOLIP*`, `IvyWorld_*`) и не распаковывает экстерьерные `CELL` внутри `GRUP "WRLD"` (сохраняя перевод интерьерных локаций `CELL` и `LCTN`).
       - При изменении размера хотя бы одной записи в любом плагине с `GRUP "WRLD"` автоматически очищает устаревшие подзаписи `WRLD -> OFST` (включая `>64 КБ` пары `XXXX + OFST`, строго по стандарту xEdit), чтобы движок никогда не читал сдвинутые байтовые смещения.
- **Автоматический сброс устаревшего кэша `CellOffsets` (`# autopilot_schema=7`):**
  - При установке/удалении переводов, работе `_StratumStringForwarder` и предполётной проверке Автопилота (`ЗАПУСК`) автоматически очищается устаревший кэш `overwrite\Data\CellOffsets\*.fco` (устраняет все предупреждения `WRLD header is outside plugin file` в `CellOffsetGeneratorF4SE.log`).

---

## [1.1.2] — 2026-12-02 (PRP Precombines & BTDX v1/v8 Texture Batch Fix + Event Horizon `deployment.winners`, `gameIni` & `MaleBody.tri` Sync)

### Критические исправления графики, ландшафта и предупреждения Anatomy
- **Защита Precombines (`PRP - Main.ba2`) и текстурных `BTDX` `v1`/`v8` архивов в Engine Doctor:**
  - Исправлена причина пропажи земли / поломанных текстур после ручного нажатия `🩺 Авто-фикс через VFS`:
    1) В `MergeDx10Ba2Archives` запрещено смешивание `BTDX v1` (zlib) и `BTDX v7/v8` (LZ4/AE) архивов в одном батче, а `StratumBatch_XX.esl` теперь ставится строго в **начало** модов (сразу после `.esm`), чтобы склеенные базовые текстуры никогда не перезаписывали HD-ретекстуры в конце списка.
    2) Распаковка мелких `Main.ba2` в loose-файлы теперь **никогда не трогает** архивы с `Meshes\Precombined\` / `Vis\` или путями, пересекающимися с вышестоящими `.ba2` (чтобы распакованные старые меши не ломали прекомбайны `PRP - Main.ba2`).
    3) Если в сборке уже установлен `Addictol` / `Buffout 4` / `Archive Limit Breaker` (снимающий лимит `.ba2` в памяти нативно), лаунчер больше не предлагает лишнюю перепаковку `.ba2` на диске.
- **Авто-лечение ошибки `Anatomy: MaleBody.tri older than the body` + поддержка `deployment.winners[]` и `gameIni.files[]` (`# autopilot_schema=6`):**
  - При нажатии **`ЗАПУСК`** Автопилот автоматически:
    1) Синхронизирует `LastWriteTime` файла морфов `MaleBody.tri` / `FemaleBody.tri` с парным `.nif` (0 изменённых байт!) — убирает окно ошибки `Anatomy found 1 problem(s)` при старте игры.
    2) Применяет все пофайловые правила победителей `manifest.json -> deployment.winners[]` (`_eh_deployment_winners`), сортирует `mirror` (`stagingFiles`) по `deploymentPriority` и переносит авторские настройки `Fallout4.ini` / `Fallout4Prefs.ini` / `Fallout4Custom.ini` из `gameIni.files[]` (сохраняя родное разрешение вашего монитора).

---

## [1.1.1] — 2026-12-02 (Hotfix: F4SE Loader `Couldn't inject DLL` / `MSVCR110.dll` `_setmaxstdio` Fix)

### Критическое исправление запуска через `f4se_loader.exe`
- **Исправлена ошибка `F4SE Loader: Couldn't inject DLL.` (`Process::InstallHook: couldn't allocate memory in target process`):**
  - В `Fallout 4` библиотека `GFSDK_GodraysLib.x64.dll` подтягивает старый рантайм `MSVCR110.dll` (VS 2012), в котором жёсткий потолок `_NHANDLE_` равен `2048` (в отличие от `8192` в `ucrtbase.dll`), а передача `8192` внутри `DllMain` вызывала `_invoke_watson` / `__fastfail(0xC0000409)` на ещё замороженном (`CREATE_SUSPENDED`) процессе `Fallout4.exe` до того, как `f4se_loader.exe` успевал поставить свой хук.
  - Теперь снятие лимита `MaxStdIO` в `StratumVFS_x64.dll` выполняется **строго вне `DllMain`** (при первом файловом обращении уже запущенного потока игры), выставляет **`8192` для `ucrtbase.dll`** и **`2048` для `msvcr110.dll` / `msvcr120.dll` / `msvcrt.dll`** под защитой `SilentCrtInvalidParamHandler`. Проверено живым запуском `f4se_loader.exe` (`0.7.9` / `1.11.240.0`).

---

## [1.1.0] — 2026-12-02 (Pre-Flight Engine Doctor: 4-Module Native C++20 VFS Auto-Healer)

### Новая подсистема: Pre-Flight Engine Doctor (`4 модуля на чистом C++20`)
- **Модуль 1 — Виртуальная авто-разгрузка `Main.ba2` (`BTDX GNRL` + RFC 1950 zlib, 0 внешних DLL):**
  - За `< 25 мс` подсчитывает все активные `.ba2` в сборке (включая ванилу, DLC и Creation Club). При превышении лимита (`> 245`) распаковывает самые мелкие мод-архивы `Main.ba2` в CAS-кэш (`cas_cache\ba2_offload\`), монтирует распакованный слой **ровно на том же приоритете, что и родительский мод** (100% сохранение порядка перезаписи), гарантирует `bInvalidateOlderFiles=1` + `sResourceDataDirsFinal=`, а исходный `.ba2` виртуально скрывает от `Fallout4.exe` через `StratumVFS` (`hide=<file.ba2>`, файлы мода на диске не трогаются).
- **Модуль 2 — Виртуальная склейка тяжёлых `Textures.ba2` без пересжатия (`BTDX DX10` Zero-Copy Batch Splicer):**
  - При превышении лимита текстурных архивов (`255 DX10`) склеивает пачки до 64 архивов `Textures.ba2` (с учётом приоритета модов) в общие `mods_patches\_StratumBa2Doctor\StratumBatch_XX - Textures.ba2` путём прямого переноса сжатых `DX10Chunk`-блоков без декомпрессии/пересжатия `.dds` (0% потерь качества и мипмапов, место на диске не раздувается в loose), создаёт невесомый 42-байтовый `StratumBatch_XX.esl` (`0` полных слотов!) и скрывает склеенные исходники через `hide=`. В любой момент откатывается кнопкой **`↺ Сброс BA2`**.
- **Модуль 3 — Универсальное снятие `MaxStdIO` (`512 -> 8192`) прямо в `StratumVFS_x64.dll`:**
  - При инициализации VFS автоматически вызывает `_setmaxstdio(8192)` во всех загруженных C-runtime процесса игры (`ucrtbase.dll`, `msvcr120.dll`, `msvcr110.dll`, `msvcr100.dll`, `msvcrt.dll`) — защищает сохранения в тяжёлых сборках Fallout 4 (OG/NG/AE), Skyrim SE/AE и Starfield даже без F4SE/SKSE-плагинов.
- **Модуль 4 — Безопасный Авто-ESL (`0x0200`) и живая панель `🩺 ENGINE DOCTOR` в интерфейсе:**
  - Автоматически находит полные `.esp`, 100% безопасные для перевода в Light-слоты (`localFormId <= 0x0FFF`, `>= 0x0800` при `HEDR < 1.0`, отсутствие собственных `CELL`/`WRLD` записей и папок `Sound\Voice\<esp>\` / `FaceGeom\<esp>\` — **без опасного авто-компактирования FormID**), и выставляет флаг `0x0200` в изолированном слое `_StratumLightFlags`.
  - В режимах **ИГРОК** и **АРХИТЕКТОР** добавлена живая полоска лимитов (`Full ESP / 254`, `ESL / 4096`, `Main BA2 / 256`, `Tex BA2 / 255`, `MaxStdIO: 8192 ✓`) с кнопкой **`🩺 Авто-фикс через VFS`**, детектором `Addictol` / `Buffout 4` / `Archive Limit Breaker` и быстрыми ссылками на Nexus.

---

## [1.0.10] — 2026-12-02 (Multi-Step Empty-Title & Localized FOMOD Replay Fix: AAF_1_11_240.DLL / LL_FourPlay / ZaZOut4)

### Исправления
- **Исправлен авто-реплей многошаговых FOMOD-установщиков с пустыми заголовками шагов `<installStep name="">` и переведёнными названиями групп (`AAF`, `ZaZOut4`, `AAF Themes`):**
  - В `AAF` все 5 шагов FOMOD имеют пустой атрибут `name=""` (а в `AAF RUS v1.8.1` названия групп переведены на русский, например *«Какая у вас версия FallOut 4 ?»* вместо *«Game Version:»*). Из-за сравнения `"" == ""` реплеер раньше сопоставлял шаги `2..5` с первым шагом `0`, пропуская шаг выбора `1.11.240 (AE)` (`LLFP=1_11_240`) и не копируя `F4SE\Plugins\AAF_1_11_240.DLL` и `LL_FourPlay_1_11_240.DLL`.
  - Теперь `ReplayFomodCollectionChoices` корректно использует позиционное сопоставление шагов и групп при пустых или переведённых заголовках, а схема `# autopilot_schema=5` при следующем нажатии **`ЗАПУСК`** за 0.2 секунды автоматически пересоберёт `AAF`, `ZaZOut4` и `AAF Themes` (оставив остальные 175 FOMOD в быстром кэше).

---

## [1.0.9] — 2026-12-02 (Creation Club / Creations Catalog Auto-Sync & Interrupted cc* Overwrite Cleanup)

### Исправления
- **Авто-проброс каталога Creation Club (`ContentCatalog.txt`, `DLCList.txt`, `UserDownloadedContent.txt`) в изолированный `profile\AppData`:**
  - Из-за полной VFS-изоляции `%LOCALAPPDATA%\Fallout4` (`isolate=1`) Fallout 4 AE (`1.11.240.0`) не видел системный `ContentCatalog.txt` (`67 КБ`, список всех 519 уже скачанных файлов Творений в `Steam\...\Data\`) и при входе в главное меню запускал повторную закачку Creation Club поверх `overwrite\Data\`.
  - Теперь STRATUM автоматически синхронизирует актуальный `ContentCatalog.txt`, `DLCList.txt` и `UserDownloadedContent.txt` из системного `%LOCALAPPDATA%` в изолированный профиль перед каждым запуском и в Автопилоте (`# autopilot_schema=4`).
- **Авто-очистка дублей и оборванных `0`-байтовых `cc*` файлов в `overwrite\Data\`:**
  - Автоматически удаляет из `overwrite\Data\` повторно скачанные или оборванные (`0 байт`) архивы `cc*.ba2` / `cc*.esl` / `cc*.esm`, которые уже присутствуют в полной проверенной папке игры `Data\` (освобождает `> 1.2 ГБ` диска и исключает чтение пустых `.ba2`).

---

## [1.0.8] — 2026-12-02 (ESL FormID-Aliasing CTD Fix, Post-Sort Translation Quarantine & EDID String Forwarder)

### Критическое исправление вылета (CTD `0x30AA89` / `MTs255.esp`)
- **Аппаратная защита от обрезки FormID в ESL (`maxSelfLocalFormId <= 0x000FFF`):**
  - В *Ivy's Hard Reset* 12 модов (включая `MTs255.esp`, `VtawWardrobe4/5.esp`, `DT_GunnerOutfitPack.esp`, `22Pack.esp`, `ASA.esp`, `CROSS_GoreCrits.esp`) заменены авторскими ESL-компактированными версиями (`Empowered`, `Anatomy Tailor`, `4estGimp`), где FormID перенумерованы в диапазон `<= 0x0FFF`. При этом установленные поверх старые русские `.esp` переводов имели некомпактированные FormID (`> 0x0FFF`, например `0x006F0E`), из-за чего флаг `0x0200` обрезал 24-битные FormID до 12 бит и сталкивал `Actor` из `IvyWorld_CW01.esp` с предметом `TESObjectMISC` (`MTs255.esp`), вызывая мгновенный вылет на заставке (`TESActorBaseData::GetFactionRank`).
  - Теперь `CopyPluginWithLightFlagW` побайтово проверяет все записи плагина и **физически блокирует выставление `0x0200`**, если хотя бы одна собственная запись имеет `localFormId > 0x000FFF`.
- **Пост-сортировочный бинарный карантин несовместимых `.esp` переводов + перенос строк по `EDID` (`EditorID`):**
  - Автопилот (`# autopilot_schema=3`, срабатывает автоматически при нажатии **`ЗАПУСК`**) сверяет таблицу FormID и сигнатуры записей каждого `.esp` перевода с финальным выигрывающим базовым плагином коллекции и автоматически переводит все 23 несовместимых/некомпактированных `.esp` переводов в `.stratum_disabled`.
  - **`String Forwarder` теперь умеет переносить локализованные строки по `EditorID` (`EDID`)**, благодаря чему компактированные ESL-моды (`MTs-255 Empowered`, `Anatomy Tailor`, `MAIM`, `GlockPlasma` и др.) сохраняют на 100% оригинальные компактированные FormID и флаг `0x0200` (0 вылетов!) **и при этом получают полный русский перевод названий и описаний**!

---

## [1.0.7] — 2026-12-02 (Zero-Click Pre-Launch Collection Auto-Migration, Instant FOMOD Cache & Manual Mods Orphan Cleanup)

### Новое и исправления
- **Автоматическая бесшовная миграция и подхват при нажатии «ЗАПУСК» (`autopilot_schema=2`):**
  - Больше не нужно переключаться в режим Игрока и искать кнопку `⚙ Подхватить и настроить` после обновления лаунчера или скачивания архивов в `manual_mods\` — при нажатии **`ЗАПУСК`** лаунчер сам за доли миллисекунды проверяет схему `.stratum` и папку `manual_mods\`, и при необходимости автоматически пересобирает `.stratum`, применяет все 594 правила `rules[]` (`TIM.dll`) и синхронизирует ESL Light-флаги (`_StratumLightFlags`, `236 / 254` полных плагинов) прямо перед стартом игры.
- **Мгновенный инкрементальный кэш FOMOD (`.stratum_fomod_sig`) и `mirror`:**
  - Повторный запуск Автопилота на огромных сборках (178 FOMOD-модов + 810 файлов `mirror`) теперь занимает **менее 1 секунды вместо ~60 секунд** за счёт сигнатурного кэширования уже собранных папок `mods_fomod\*`.
- **Авто-очистка устаревших `mods\_manual_*`:**
  - Если архив в `manual_mods\` был заменён или удалён (например, замена `AAF_V1-8-3.7z` на `AAF_V1-8-1.7z`), старая распакованная папка `_manual_*` автоматически удаляется без дублей и конфликтов.

---

## [1.0.6] — 2026-12-02 (Auto ESL Light-Flag Synchronizer & Event Horizon rules[] Conflict Solver)

### Новое и исправления
- **Автоматическая синхронизация ESL Light-флагов (`0x0200`) в Автопилоте и Переводах (`mods_patches\_StratumLightFlags`):**
  - Автопилот и Центр переводов теперь автоматически читают флаг `light: true` (`plugins.lightFlagBit`) из `manifest.json` / `collection.json`, а также отслеживают случаи, когда установленный перевод `.esp` потерял флаг ESL, который был у базового английского плагина.
  - Неразрушающе копирует только выигрывающие плагины (полностью сохраняя русский текст переводов и String Forwarder!) в верхний VFS-слой `mods_patches\_StratumLightFlags\` с выставленным битом `0x0200` (исходные архивы и файлы модов на диске не изменяются!). На реальной коллекции *Ivy's Hard Reset* (1 120 плагинов + 169 переводов) снижает число полных слотов с `289 / 254` до **`236 / 254`** без единой потери перевода.
- **Полная поддержка правил разрешения конфликтов Event Horizon `rules[]`:**
  - Автопилот теперь применяет все правила `rules[]` (`nexus:<modId>:<fileId>`, `external:<sha256>`, `external:staging:<hash>`, типы `after` и `before`) в топологической сортировке слоёв `.stratum` наравне с `modRules[]` Vortex.
  - Решает все 594 авторских конфликта в *Ivy's Hard Reset*, включая приоритет AE 1.11.240 `TextInput Menu - RD\F4SE\Plugins\TIM.dll` над старым Old-Gen `TextInputMenu\F4SE\Plugins\TIM.dll` (**0 проблем и 0 предупреждений Vitals**).

---

## [1.0.5] — 2026-12-01 (Smart External-Mod Filename & Version Matcher Fix)

### Исправления
- **Исправлено распознавание скачанных внешних архивов в `manual_mods\` и во встроенном браузере:** перед сравнением теперь автоматически отрезаются расширения `.7z` / `.zip` / `.rar` / `.tar.gz`, префикс `_manual_` и браузерные суффиксы `(1)` / `+2`, а также поддерживается совпадение по длинному общему префиксу (например, `1387286231_UAPv2.6.64-1.7z` мгновенно распознаётся как `1387286231_UAPv2.6.64-1+2`, а `AAF_V1-8-3.7z` — как `AAF_V1-8-1`).

---

## [1.0.4] — 2026-12-01 (Built-In Browser Download Manager, Anti-Duplicate Guard & Clickable Mod Sidebar)

### Новое
- **Полноценный встроенный Менеджер загрузок внутри WebView2-браузера STRATUM**:
  - **Защита от случайных повторных кликов (Anti-Duplicate Guard):** если файл с таким же именем или URL уже загружается, повторная загрузка автоматически отменяется с жёлтым уведомлением `⚠ Дубликат отменён` (больше никаких тройных параллельных скачиваний!).
  - **Полный контроль загрузок (`⏸ Пауза` / `▶ Продолжить` / `✕ Отменить`):** через нативный `ICoreWebView2DownloadOperation` с удалением отменённого недокачанного файла и **живой скоростью загрузки (МБ/с)** прямо в шапке и в боковой панели.
  - **Кликабельная боковая панель-список нужных модов (`📋 Список X/N`)** слева прямо в окне браузера: сразу показывает полный список необходимых архивов сборки с живым статусом (`✅` уже в `manual_mods\`, `⬇` качается с % и МБ/с, `🎯` открыт сейчас, `○` ждёт) — можно нажать прямо на любой мод или листать кнопкой **`Следующий ▶`**.
- **Усиленный аудит приватности релизов:** `Publish-Beta.ps1` дополнительно гарантирует 0 файлов `webview_browser_cache`, `Cookies`, `Local State` или API-ключей в каждом публикуемом ZIP-релизе.

---

## [1.0.3] — 2026-12-01 (Feedback Modal Layout Fix & Always-Visible Topbar OTA Updater)

### Новое
- **Кнопка проверки и установки обновлений по воздуху (`↻ Обновления` / `⬆ Обновить vX.Y.Z`) всегда на видном месте в шапке**:
  - В 1 клик проверяет наш сервер `api.stratum-core.com`, показывает журнал изменений текущей или новой версии и при наличии обновления загорается ярким золотым пульсирующим стилем для мгновенного обновления по воздуху (с проверкой `SHA-256` и бэкапом `rollback_prev\`).

### Исправления
- **Исправлен уход окна вверх при открытии формы баг-репорта (`🐞`)**:
  - Переведены `html`, `body` и `.monolith-shell` с `overflow: hidden` на `overflow: clip`, а `.settings-stage` на `position: fixed; z-index: 600` (исключён баг автопрокрутки Chromium/WebView2 при `.focus()`).
  - Добавлен `focus({ preventScroll: true })`, принудительный сброс `scrollTop = 0`, адаптивный `max-height` для всех экранов и закрытие модалок обратной связи / OTA клавишей `Esc`.

---

## [1.0.2] — 2026-12-01 (Embedded WebView2 Download Browser, Event Horizon Support & Full 8-Language Localization)

### Новое
- **Встроенный WebView2-браузер загрузчика модов (`🌐 Установить доп. контент`)**:
  - Работает на нативном системном Edge WebView2 (без раздувания `.exe` тяжёлым Chromium), хранит куки/логины (LoversLab, Discord, Tumblr, MediaFire) в изолированном профиле `ui\webview_browser_cache`.
  - Аппаратный C++ перехват `ICoreWebView2_4::add_DownloadStarting`: все скачивания автоматически перенаправляются напрямую в `profiles\<профиль>\manual_mods\` **без диалогов «Сохранить как»** и без ручного выбора папки.
  - **Плавающая HUD-панель + умная визуальная подсветка кнопок («куда тыкать»):** показывает точное имя нужного файла, инструкцию автора, живой прогресс загрузки, очередь `1 / N`, кнопку «Следующий ▶» и подсвечивает нужную кнопку/строку на странице пульсирующей золотой рамкой `👇 ТЫКНИ СЮДА (STRATUM)` (включая динамические окна выбора файлов LoversLab через `MutationObserver`).
- **Нативная поддержка формата коллекций Event Horizon (`manifest.json` v3)**:
  - Автоматическое чтение `manifest\manifest.json`, если стандартный `collection.json` пуст — STRATUM теперь из коробки поддерживает **все 3 формата модпаков** (**Nexus Vortex + Wabbajack + Event Horizon**).
  - Поддержка 148+ встроенных `manifest\bundled\<sha256>` модов, авторских хардлинк-оверрайдов `manifest\mirror\<sha256>`, FOMOD-выборов (`install.fomodSelections`), точного порядка плагинов (`plugins.order`) и отображения внешних не-Nexus файлов в карточке «🧩 Внешние моды коллекции».
- **Живой прогресс-бар для крупных пакетов `collection_manifest.7z`** (13+ ГБ встроенных модов): показывает скачанные ГБ и скорость МБ/с в реальном времени во время загрузки манифеста.
- **Гибридное монтирование Script Extender'ов (Root + `Data\Scripts`)**: загрузчик и DLL (`f4se_loader.exe`, `f4se_*.dll`) монтируются в корень игры, а `Scripts\*.pex` — чисто в `Data\Scripts\` без замусоривания `Data\`.
- **Защита запуска (Pre-Launch Guard)**: кнопка `ЗАПУСК` блокирует случайный старт во время незавершённой установки/автопилота (`collection_installing`) или при отсутствии обязательного F4SE/SKSE64 (`se_missing`), больше никогда тихо не открывая стандартный `Fallout4Launcher.exe`.
- **Zero-Copy авто-разворот вложенных папок `Data\`** у Bethesda-модов, содержащих `README`/`Optional` рядом с `Data\`.

### Исправления
- **100% перевод динамических карточек и предупреждений на все 8 языков:** переведены захардкоженные теги карантина (`outdated`, `ESL/ESM flag mismatch`, `DLL blocked`) и все уведомления Pre-Flight Guard; при переключении языка в шапке (`RU ↔ EN` и все 8 локалей) мгновенно перерисовываются карточки Pre-Flight, Переводов и Внешних модов.

---

## [1.0.1] — 2026-12-01 (Beta Infrastructure & External Mods Release)

### Новое
- **Встроенная система обратной связи (`🐞 Отзыв / Баг`)**: отправка баг-репортов, проблем со сборками и идей прямо из лаунчера в изолированный R2-бакет `stratum-feedback` на `api.stratum-core.com` с выдачей номера тикета (`STR-YYYYMMDD-XXXXXX`) и опциональным авто-сбором обезличенной диагностики (автоматически вырезаются API-ключи и имя пользователя Windows).
- **Автообновление по воздуху (OTA Updater)**: автоматическая проверка новых версий в канале `beta`, просмотр журнала изменений прямо в лаунчере, загрузка архива с живым прогрессом, аппаратная проверка `SHA-256` (Windows CNG), бэкап `rollback_prev\` и атомарное обновление бинарников и интерфейса без затрагивания профилей, модов, настроек и ключей.
- **Глобальная поддержка не-Nexus модов в коллекциях**:
  - Автоматическое zero-copy монтирование встроенных модов из `manifest\bundled\` (критично для крупных коллекций с 5–150 встроенными патчами/мешами).
  - Карточка **«🧩 Внешние моды коллекции»** на Главной профиля: живой статус всех `direct`-ссылок (со встроенной кнопкой `⬇ Скачать` и прогрессом МБ/с) и ручных `browse`-модов (LoversLab / Discord / Tumblr) + 1-клик открытие `manual_mods\` и авто-распаковка/монтирование по кнопке «Подхватить и настроить».
- **Кинематографичный замыленный оверлей удаления и очистки (`#purgeOverlay`)**: живой прогресс-бар, счётчик удалённых файлов и освобождённых ГБ в реальном времени через `GET /api/profiles/delete/status` при полном удалении профиля или очистке архивов `downloads\`.
- **Улучшения BYOF `.wabbajack` + Octodiff (по результатам живого теста на *Welcome to Paradise*)**:
  - Автоматический редирект `CreateBSA` (`TEMP_BSA_FILES`) в нативные VFS loose-файлы целевого мода.
  - Поддержка `TransformedTexture` (распаковка исходной `.dds` в целевой слой).
  - Умный пропуск ненужных бинарных архивов самого Mod Organizer 2 (`Mod.Organizer-*.7z`).

### Исправления
- Все JSON-ответы локального API теперь отдают `Content-Type: application/json; charset=utf-8` (исправлена работа с кириллическими названиями профилей во внешних клиентах).
- Защита от удаления файлов профиля, если игра в этом профиле сейчас запущена (`HTTP 409 profile_running`).

---

## [1.0.0] — 2026-12-01 (Initial Monolith Release)

### Основное
- Clean-room x64 VFS v2 (`StratumVFS_x64.dll`), процессный хост (`StratumRun.exe`), CAS-компилятор (`StratumPack.exe`) и нативный интерфейс Win32 + WebView2 (`StratumUI.exe`, ~4.4 МБ, 0 угроз Windows Defender).
- Подтверждённый живой запуск 4 флагманов с идеально чистой папкой Steam: **Fallout 4** (*A StoryWealth*, 944 мода / 723 плагина), **Skyrim SE 1.6.1170** (52/52 SKSE64 + 55 авто-переводов RU), **Cyberpunk 2077 v2.5** (*Welcome to Night City*, 440 слоёв / 2s REDScript / 758 Mod Settings), **Mount & Blade II: Bannerlord v1.5.7 + NavalDLC** (SubModule DAG + LauncherData.xml + BLSE).
- Браузерная панель вкладок, Менеджер профилей (`☰`), ПКМ-меню, Zero-Copy клонирование (0 МБ), очистка кэша `downloads\`, 3-режимное безопасное удаление.
- Pre-Flight Compatibility Guard + 1-клик автоустановщик точной версии Script Extender (F4SE, SKSE64, RED4ext, BLSE, SFSE, xNVSE, OBSE64) прямо в VFS.
- 8-язычный интерфейс и Авто-русификатор с `TES4 String Forwarder` и 5-слойным щитом от вылетов.
- User Fork Layer («Анти-Rule-11») + Clean Test Mode (`--clean-base`) + Time Machine + Smart Crash Radar v2.
