# OpenBB — Need for Speed: ProStreet TAS Suite

Гибридная TAS-система с 100% бит-в-бит детерминизмом для **Need for Speed: ProStreet (PC, v1.1 x86)**:

* **`NFSProStreet.TAScore.dll`** *(C++20, MSVC x86 — JetBrains CLion)* — тонкое нативное ядро внутри `nfs.exe`:
  * хуки `0x004CED27` (`SimTickPreGate` — пауза физики / Frame Advance + синхронный `GlobalClock` в паузе), `0x004CED4E` (`TickBoundary` — полный 8-блочный `StateSync` + `3-PRNG Lock` + `QPC` замер `RTA`), `0x0041B3D0` (`PreProcessInputs` — 72-байтный вектор вводов);
  * полная защита состояния регистров x87 FPU и SSE2 через `fxsave`/`fxrstor`;
  * динамический якорь **`GlobalClock`** (`Scenario 2 -> Scenario 1`): автозахват натурального значения при первой загрузке гонки и точное переиспользование при каждой перезаписи через `Пауза -> Рестарт`.
* **`OpenBB.exe`** *(C# / .NET 8 WPF x86 — JetBrains Rider)* — внешний клиент и редактор ленты:
  * прямое внедрение/выгрузка `NFSProStreet.TAScore.dll` в `nfs.exe` (ASI Loader не требуется);
  * связь без потерь через `Shared Memory` (`Local\OpenBB_NFSPS_Shm_v1`);
  * живая телеметрия, контроль десинка по контрольным точкам (`FNV-1a`), Frame Advance (`F5` / `F6`), Turbo (`F7`), прозрачный HUD-оверлей (`F8`), редактор ленты и RLE-формат `.pstas`.

## Сборка в JetBrains CLion + Rider

1. **Ядро (`NFSProStreet.TAScore.dll`) в JetBrains CLion:**
   * Откройте папку `OpenBB/core` в CLion.
   * В `Settings -> Build, Execution, Deployment -> Toolchains` выберите **Visual Studio** и укажите `Architecture: x86`.
   * Выберите пресет `clion-x86-release` и нажмите **Build**. Готовая DLL появится в `OpenBB/bin/NFSProStreet.TAScore.dll`.
2. **Клиент (`OpenBB.exe`) в JetBrains Rider:**
   * Откройте `OpenBB/client/OpenBB.sln` в Rider.
   * Выберите конфигурацию `Release | x86` и нажмите **Build**.
   * Готовый `OpenBB.exe` соберётся в ту же папку `OpenBB/bin/OpenBB.exe` рядом с DLL.

## Порядок работы

1. Запустите *Need for Speed: ProStreet* (`nfs.exe`), затем `OpenBB/bin/OpenBB.exe` и нажмите **Attach & Inject DLL**.
2. Загрузите заезд — на первом `Unfreeze` ядро автоматически захватит натуральный `GlobalClock` текущей трассы (**Сценарий 2**).
3. Для записи или перезаписи откройте Паузу (`Esc`), нажмите **1. Arm RECORD** и выберите «Рестарт заезда» (ядро автоматически откатит `GlobalClock` на якорь из Сценария 2).
4. Для проверки или просмотра откройте Паузу (`Esc`), нажмите **2. Arm REPLAY**, выберите «Рестарт заезда» и отпустите управление.
