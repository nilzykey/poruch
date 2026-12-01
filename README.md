# Поруч

Голосовий зв'язок між двома людьми в навушниках: Android + iPhone, без інтернету, серверів і оплати.

## Встановлення

**Android.** Скопіюйте `Poruch.apk` на телефон, відкрийте, дозвольте встановлення з цього джерела.
У налаштуваннях батареї для «Поруч» виберіть «Без обмежень».

**iPhone** (Windows-ПК, безкоштовний Apple ID, далі без ПК):
1. ПК: iTunes (`winget install -e --id Apple.iTunes`), драйвер (`winget install -e --id Apple.AppleMobileDeviceSupport`, winget-пакет iTunes його не містить) та iloader (`winget install -e --id nabdev.iloader`).
2. iPhone: LocalDevVPN з App Store.
3. Кабель → «Довіряти» → iloader: увійти в Apple ID, вибрати iPhone, Install SideStore (Stable).
4. iPhone: Параметри → Основні → VPN і керування пристроєм → довіряти, перезапустити;
   Параметри → Приватність і безпека → Режим розробника.
5. LocalDevVPN: Connect. SideStore: увійти тим самим Apple ID, My Apps → «7 DAYS».
6. Зберегти `Poruch.ipa` у «Файли», у SideStore: My Apps → «+» → вибрати файл.

Підпис діє 7 днів: раз на кілька днів увімкніть LocalDevVPN і поновіть обидва застосунки в SideStore.
Запасний варіант: [Sideloadly](https://sideloadly.io) з автопоновленням через ПК.

## Користування

1. Підключіть навушники. На обох телефонах відкрийте «Поруч», введіть **однакове** кодове слово, «Увімкнути».
2. Дозвольте мікрофон, Bluetooth, сповіщення (Android) і локальну мережу (iPhone).
3. Далі достатньо раз відкрити застосунок. Екран можна вимкнути. Не змахуйте його зі списку на iPhone.

Основний канал: Bluetooth LE напряму, тому iPhone може бути на Wi-Fi кафе.
Якщо телефони в одній мережі (зокрема точка доступу Moto), голос дублюється через Wi-Fi.

## Будова

- `core/`: спільне ядро C++ (RNNoise, Opus, шлюз, вирівнювання гучності, буфер, вилучення власного голосу, шифрування Monocypher).
- `android/`, `ios/`: оболонки звуку та зв'язку.
- `core/tests/simulate.py`: симуляція двох телефонів на записах [MS-SNSD](https://github.com/microsoft/MS-SNSD).
- Збірка APK та IPA: GitHub Actions.
