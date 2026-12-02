# Drzewo miksera i subtraktora — plan algorytmu

Jak z opisu „kto mówi do kogo” zbudować graf `Mixer`/`Subtractor`, który daje
każdemu słuchaczowi dokładnie jego miks, przy możliwie małej liczbie dodawań i
odejmowań na próbkę.

Status: plan, nie zaimplementowane.

## 1. Model

### Urządzenia
Każde urządzenie ma dwie niezależne flagi:

| mówi | słucha | przypadek |
|---|---|---|
| tak | tak | zwykły beltpack |
| nie | tak | tylko odsłuch |
| nie | nie | nieaktywne: nie wchodzi do grafu |
| tak | nie | (np. sam mikrofon) — model obsługuje to bez zmian |

### Grupy i trasy mowy
- Urządzenie jest **członkiem** zera lub więcej grup. Członek grupy słyszy to, co
  jest mówione do tej grupy.
- Urządzenie, które mówi, ma **cele mowy**:
  - jedna grupa,
  - kilka grup,
  - broadcast (wszyscy słuchający),
  - jeden do jednego (konkretne urządzenie).
- Broadcast to wirtualna grupa `ALL`, do której należy każde słuchające urządzenie.
  Jeden do jednego to wirtualna grupa jednoosobowa `DIRECT(d)`.
  Dzięki temu dalej są tylko grupy.
- Peer to peer, gdy obie osoby mówią: `d1 → DIRECT(d2)` i `d2 → DIRECT(d1)`.
  Każde słyszy drugie, nikt siebie — bez osobnego przypadku w algorytmie.

### Suma grupowa
Suma grupowa `S_g` to suma wszystkich urządzeń **mówiących do** grupy `g`
(niezależnie od tego, czy są jej członkami).

### Wyjście docelowe
Dla słuchacza `L`:

```
źródła(L) = { s : s mówi do którejkolwiek grupy, której L jest członkiem } \ { L }
y_L       = Σ x_s  po s ∈ źródła(L)
```

- Każde źródło liczy się **raz**, nawet jeśli dociera do `L` przez kilka grup.
- `L` nie słyszy samego siebie (mix-minus).
- Pusty zbiór → cisza, wyjście nie wymaga żadnej operacji.

### Reprezentacja
Każde wyrażenie (wyjście, suma grupowa, węzeł pośredni) to **wektor
współczynników** po źródłach, `c ∈ int8[N]`. Wyjście docelowe ma
współczynniki w `{0, 1}`. Węzły pośrednie mogą mieć `−1` albo `2`
(np. `S_B + S_C`, gdy źródło mówi do obu grup) — końcowe wyjście musi wrócić do
`{0, 1}`.

### Postać końcowa: jedno odejmowanie
Każde wyjście ma postać

```
y_L = P_L − N_L
```

gdzie `P_L` i `N_L` to **sumy dodatnie** (same plusy). Wszystkie węzły pośrednie
to sumy dodatnie (`Mixer`); jedyne odejmowanie jest na samym końcu (`Subtractor`
z `sum = P_L`, `own = N_L`). Gdy `N_L` jest puste, wyjście to po prostu `P_L`.
Nie ma `Subtractor`a odejmującego wiele wejść ani łańcuchów odejmowań: kilka
odejmowanych składników to po prostu jedna suma `N_L`.

### Wagi w `Mixer` i publikowanie układu
`Mixer` sumuje wektor wpisów `Entry { Input* input; uint8_t weight; }` (suma
`Σ weight·x`). Dzięki wagom `N_L` może zawierać to samo źródło kilka razy
(np. `2·d3`).

Układ zmienia się **całym wektorem naraz**, nie pojedynczymi komendami:
- **Pula jest w `Mixer`, ale należy do wątku sterującego** (tylko on ją
  modyfikuje): 3 układy zarezerwowane na `kMaxInputs`, więc zmiana układu nie
  alokuje ani nie zwalnia pamięci.
- Zmiana: moduł drzewa buduje układ u siebie i woła `mixer.publish(układ)`
  (span). `publish` kopiuje go do wolnego slotu puli (≤ 128 wpisów) i wystawia
  RT surowy wskaźnik przez `std::atomic<const Layout*>` z numerem wersji.
  Wywołujący nigdy nie dotyka wektora czytanego przez RT. Wątek RT na początku
  ticku czyta wskaźnik i od razu liczy na nowym układzie. RT niczego nie
  posiada, nie zwalnia i nie alokuje.
- Po każdym ticku RT zapisuje atomowo numer wersji, którą widział. Slot jest
  wolny dopiero, gdy RT potwierdził nowszą wersję. Gdy wolnego slotu nie ma
  (dwie publikacje między tickami), `publish` zwraca `false` i niczego nie
  zmienia — moduł drzewa ponawia po `synced()`.
- `publish` odrzuca: brak inputu, ten sam input dwa razy (od tego jest waga),
  wagę 0, więcej niż `kMaxInputs` wpisów, input o innym `frames()` niż Mixer
  oraz sam Mixer jako własne wejście. Cykle pośrednie sprawdza moduł drzewa
  (ma widok całego grafu; weryfikacja w kroku 8).
- Niszczenie (np. inputów, które wypadły z układu, albo całego Mixera) też
  tylko na wątku sterującym i pod tym samym warunkiem: RT potwierdził wersję,
  w której już ich nie ma.
- Dlaczego nie niszczyć na Mixerze: `shared_ptr` niszczy obiekt na wątku, który
  zwolni ostatnią referencję — byłby to wątek RT, a `free` (tym bardziej kaskada
  destrukcji węzłów po kilka MB) nie ma ograniczonego czasu. `std::atomic<std::shared_ptr>`
  też odpada: nie jest lock-free.

Żeby graf nie rozjechał się z oczekiwaniami, `Mixer` daje wątkowi sterującemu:
- `weight(x)` — waga w ostatnio opublikowanym wektorze,
- `synced()` — czy wątek RT widział już ostatnio opublikowaną wersję.

Gdy `synced()` jest prawdą, miks liczy się dokładnie na opublikowanym wektorze.
Budowniczy grafu sprawdza to przed uznaniem podmiany za zakończoną.

### Koszt
Koszt grafu to liczba operacji na próbkę: każde dodanie, każde odejmowanie i
każde mnożenie przez wagę > 1 to 1 operacja.

## 2. Algorytm

Uruchamiany na wątku sterującym przy każdej zmianie konfiguracji, nigdy na
wątku RT.

### Krok 1. Sumy nieoptymalne (na piechotę)
Dla każdego słuchacza `y_L = x_a + x_b + …` po `źródła(L)`.
Koszt: `|źródła(L)| − 1`. To jest punkt odniesienia i zawsze poprawny wariant.

### Krok 2. Sumy grupowe
Dla każdej grupy `g` z co najmniej jednym mówiącym: `S_g = Σ x_s` po mówiących
do `g`. Koszt: `|mówiący(g)| − 1`, liczony **raz** i współdzielony przez
wszystkie wyjścia, które go użyją.

### Krok 3. Suma globalna urządzenia
Dla słuchacza `L` będącego w grupach `B, C, …`:

```
G_L = S_B + S_C + … (+ S_ALL + S_DIRECT(L))
```

`G_L` ma współczynnik `k` przy źródle, które mówi do `k` grup słuchacza. Żeby
wrócić do `y_L`, odejmujemy **naddatki** jako jedną sumę:
- źródło policzone `k > 1` razy → w naddatkach `k − 1` razy,
- `L`, jeśli sam mówi do którejś ze swoich grup → w naddatkach tyle razy, ile
  razy występuje w `G_L`.

```
P_L = G_L
N_L = Σ naddatki
y_L = P_L − N_L
```

Naddatek występujący `m > 1` razy wchodzi do `N_L` jako jedno wejście z wagą
`m` (patrz „Wagi w `Mixer`”).

### Krok 4. Wybór wariantu per wyjście
Porównaj koszt krańcowy:

```
koszt_nieoptymalny(L) = |źródła(L)| − 1
koszt_globalny(L)     = (|P_L| − 1) + koszt(N_L) + 1   (ostatnie: jedno odejmowanie; gdy N_L puste: |P_L| − 1)
koszt(N_L)            = (liczba różnych wejść − 1) + liczba wejść z wagą > 1
                        + koszt sum grupowych, których nie używa jeszcze żadne inne wybrane wyjście
```

Wybierz tańszy. Sumy grupowe są współdzielone, więc decyzja jest zachłanna:
najpierw wyjścia, dla których wariant globalny wygrywa nawet z pełnym kosztem
sum grupowych, potem pozostałe z kosztem krańcowym (sumy już opłacone liczą się
jako 0). Remis → wariant z mniejszą głębokością, potem nieoptymalny (nie
tworzy współdzielonego węzła).

### Krok 5. Docelowy zestaw sum
Wynik kroku 4: każde wyjście jako para zbiorów składników `(P_L, N_L)`, np.
`P_1 = {S_G1, x_6}`, `N_1 = {x_1}`. Do optymalizacji idzie **zbiór sum
dodatnich**: wszystkie `P_L`, wszystkie niepuste `N_L` i sumy grupowe. Każda z
nich to zbiór węzłów bez znaków.

### Krok 6. Sumy częściowe z par
Wspólne podwyrażenia w sumach dodatnich (zachłannie):

1. Dla każdej sumy wypisz wszystkie pary jej składników `{a, b}`
   (nieuporządkowane — same plusy, znaków nie ma).
2. Policz, w ilu sumach występuje każda para.
3. Weź parę z największą liczbą wystąpień (≥ 2). Remis → deterministycznie
   (najniższe identyfikatory).
4. Utwórz węzeł `Q = a + b` (1 operacja) i podstaw go we wszystkich sumach,
   w których para występuje. Oszczędność: `wystąpienia − 1` operacji.
5. Powtarzaj, aż żadna para nie występuje w ≥ 2 sumach.

Pary są liczone łącznie po stronach `P` i `N` — ta sama suma częściowa może
służyć jednemu wyjściu w `P`, a innemu w `N`.

### Krok 7. Sumy końcowe
Każda suma, która ma jeszcze więcej niż 2 składniki, jest składana z pozostałych
składników (jeden `Mixer` z wieloma wejściami). Na końcu każde wyjście to
`P_L − N_L`: jeden `Subtractor`, albo samo `P_L`.

### Krok 8. Weryfikacja i rekonfiguracja drzewa
1. **Weryfikacja (zawsze):** rozwiń każde wyjście grafu do wektora
   współczynników i porównaj z wektorem docelowym z §1. Niezgodność → nie
   podmieniaj drzewa, zostaw stare, zgłoś błąd.
2. **Mapowanie na klasy:**
   - każdy węzeł pośredni (same plusy) → `Mixer`,
   - wyjście `P_L − N_L` → `Subtractor(sum = P_L, own = N_L)`; wyjście bez `N_L`
     czyta `P_L` bezpośrednio,
   - wejścia → `JitterBuffer` każdego mówiącego.
3. **Podmiana w trakcie działania:** nowy graf budowany na wątku sterującym,
   podłączany do wyjść jednym atomowym przełączeniem na granicy ticku (np. przez
   kolejkę komend jak w `Mixer`). Stary graf żyje jeszcze co najmniej jeden
   tick (reguła życia z `Mixer.hpp`). Na wątku RT bez alokacji i bez blokad.

## 3. Przykład

Grupy: `G1 = {d1, d2, d3}`, `G2 = {d3, d4, d5}`.
Mowa: `d1 → G1`, `d2 → G1`, `d3 → G1, G2`, `d4 → G2`, `d6 → broadcast`.
`d5` tylko słucha, `d6` nie jest w żadnej grupie.

Sumy grupowe: `S_G1 = d1 + d2 + d3` (2), `S_G2 = d3 + d4` (1), `S_ALL = d6` (0).

Koszt globalny podany jako „operacje wyjścia + sumy grupowe jeszcze nieopłacone”:

| słuchacz | źródła | nieoptymalnie | globalnie | wybór |
|---|---|---|---|---|
| d1 | d2, d3, d6 | 2 | `S_G1 + d6 − d1`: 2 + 2 = 4 | nieoptymalnie |
| d2 | d1, d3, d6 | 2 | `S_G1 + d6 − d2`: 2 + 2 = 4 | nieoptymalnie |
| d3 | d1, d2, d4, d6 | 3 | `(S_G1 + S_G2 + d6) − 2·d3`: 2 + 1 + 1 + 3 = 7 | nieoptymalnie |
| d4 | d3, d6 | 1 | `S_G2 + d6 − d4`: 2 + 1 = 3 | nieoptymalnie |
| d5 | d3, d4, d6 | 2 | `S_G2 + d6`: 1 + 1 = 2 | remis → nieoptymalnie |
| d6 | — | 0 | — | cisza |

Grupy są tu za małe, żeby sumy grupowe się opłaciły — krok 4 wybiera wszędzie
wariant nieoptymalny (razem 10 operacji). Krok 6 i tak znajduje wspólną parę:
`(+d3, +d6)` występuje w `y_d1`, `y_d2`, `y_d4`, `y_d5` → `Q = d3 + d6`.

```
Q    = d3 + d6           1
y_d1 = d2 + Q            1
y_d2 = d1 + Q            1
y_d3 = d1 + d2 + d4 + d6 3
y_d4 = Q                 0   (wyjście czyta węzeł Q bezpośrednio)
y_d5 = d4 + Q            1
                        --
                         7   (na piechotę: 10)
```

Krok 4 pilnuje, żeby wybór wariantów nigdy nie był gorszy od nieoptymalnego, a
krok 6 tylko zmniejsza koszt — wynik nigdy nie przekracza wariantu na piechotę.

Sumy grupowe opłacają się przy dużych grupach. Jedna grupa, 20 urządzeń,
wszyscy mówią i słuchają:

```
na piechotę: 20 wyjść × 18 dodawań            = 360
globalnie:   S (19) + 20 × (S − self) (20)     =  39
```

## 4. Szybkość przeliczenia

Dwa cele naraz: operator czeka krótko na nowy miks, a procesor nie dostaje
bezsensownych pików — ani na wątku RT (drogi graf przejściowy), ani na wątku
optymalizacji.

### Kiedy podmieniać graf
- Zmiana konfiguracji uruchamia przeliczenie. Do podmiany gra **stary** routing.
- Podmiana następuje, gdy **gotowa jest wersja finalna** (optymalizacja się
  skończyła), albo — jeśli trwa dłużej — **100 ms po pierwszej
  niezastosowanej zmianie**, na najlepszy graf znaleziony do tej pory. Wtedy
  optymalizacja trwa dalej, a wersja finalna podmienia graf przejściowy, gdy
  będzie gotowa.
- 100 ms liczy się od **pierwszej** niezastosowanej zmiany, nie od ostatniej:
  seria szybkich zmian nie przesuwa terminu w nieskończoność.
- 100 ms to pole configu, nie stała w kodzie.
- Graf przejściowy to zawsze co najmniej wariant z sumami grupowymi
  (kroki 2–5), **nigdy na piechotę**: dla 128×128 wariant na piechotę to
  ~16 tys. dodawań na próbkę (~650 tys. na tick 2,5 ms) — właśnie ten pik na
  wątku RT, którego unikamy.

### Zmieniamy tylko to, co się zmieniło
- Każdy węzeł identyfikuje jego **zbiór składników z wagami** (posortowana
  lista + hash). Ten sam zbiór → ten sam węzeł, w całym grafie.
- Nowa konfiguracja: porównujemy zbiory źródeł każdego wyjścia i sumy grupowe
  ze starymi. Przeliczane są **tylko wyjścia, których zbiory się zmieniły**.
- Zmienione wyjścia najpierw szukają gotowych węzłów o tym samym zbiorze, zanim
  powstanie nowy. Zmiana jednej osoby w jednej grupie dotyka kilku wyjść, nie 128.
- Węzły mają licznik odwołań. Nieużywane są usuwane dopiero po podmianie, gdy
  stary graf przeżył co najmniej jeden tick (reguła życia z `Mixer.hpp`).
- Liczniki par w kroku 6 trzymane w mapie `para → liczba sum` i aktualizowane
  tylko dla sum zmienionych przez podstawienie.

### Zmiana w trakcie trwającej optymalizacji
- Optymalizacja sprawdza flagę anulowania co iterację i przerywa się.
- Nowe przeliczenie startuje od nowej konfiguracji, ale **korzysta z węzłów już
  utworzonych** przez przerwaną optymalizację (identyfikowane zbiorem składników),
  więc praca nie przepada.
- Termin 100 ms dalej liczy się od pierwszej niezastosowanej zmiany.

### Obciążenie wątku optymalizacji
- Osobny wątek o niskim priorytecie (nie RT, nie sterujący).
- Budżet czasu (pole configu): po jego przekroczeniu optymalizacja oddaje
  najlepszy graf do tej pory. Każdy stan pośredni jest poprawny.
- Szacunek kosztu dla 128 wejść × 128 wyjść (do potwierdzenia benchmarkiem
  przy implementacji):
  - typowo (grupy + kilka naddatków na wyjście): wyrażenia po kilka
    składników → pojedyncze do kilkunastu ms;
  - pesymistycznie (128 wyjść po ~128 różnych składników, brak wspólnych grup):
    ~1 mln par na start, do ~16 tys. iteracji łączenia → setki ms lub więcej.
    Tu działa budżet czasu i podmiana po 100 ms.
- Benchmark 128×128 (typowy i pesymistyczny) jest częścią implementacji.

### Głębokość drzewa
Nie optymalizujemy: wszystkie węzły liczy jeden wątek w jednym ticku, więc czas
to suma operacji, a nie wysokość drzewa. Głębokość zacznie mieć znaczenie
dopiero przy miksowaniu na kilku rdzeniach (§9).

## 5. Złożoność

`N ≤ 128` źródeł, do 128 wyjść, `t` składników na wyrażenie.

- Kroki 1–5: `O(wyjścia × grupy + Σ |źródła|)`.
- Krok 6: liczenie par `O(Σ t²)` na iterację, iteracji co najwyżej tyle, ile
  łącznie składników. Dla 128 wyjść po ~128 składników to miliony prostych
  operacji — milisekundy na wątku sterującym. Można przyspieszyć, aktualizując
  liczniki par tylko w zmienionych wyrażeniach.
- Weryfikacja: `O(węzły × N)`.

## 6. Zakres liczbowy

Każdy węzeł pośredni to suma dodatnia źródeł o współczynnikach ≤ 2, więc
`|wartość| ≤ 2 × 128 × 32768 ≈ 8,4e6` niezależnie od głębokości drzewa. Mieści
się w int32 z dużym zapasem; odejmowanie na int32 jest dokładne (bez przycinania
do int16 po drodze — przycina dopiero `toL16` na wyjściu).

## 7. Testy

- Każdy przypadek z §1: mówi i słucha, tylko słucha, nieaktywne, tylko mówi.
- Każdy typ mowy: jedna grupa, kilka grup, broadcast, jeden do jednego, peer to
  peer (obie strony mówią), ich mieszanki.
- Każde wyjście ma co najwyżej jedno odejmowanie.
- Naddatek podwójny trafia do `N` z wagą 2; `Mixer.weight(x)` zgodne z
  oczekiwaniem, `synced()` po zastosowaniu komend.
- Podmiana: final przed 100 ms → jedna podmiana; optymalizacja dłuższa → podmiana
  na graf przejściowy po 100 ms od pierwszej zmiany, potem na final; seria zmian
  nie przesuwa terminu.
- Przyrostowo: zmiana jednej trasy przelicza tylko dotknięte wyjścia, reszta
  węzłów zostaje (te same obiekty).
- Anulowanie: nowa zmiana w trakcie optymalizacji → poprawny graf dla nowej
  konfiguracji, węzły przerwanej optymalizacji użyte ponownie.
- Benchmark 128×128: typowy i pesymistyczny, czas i liczba operacji.
- Źródło w kilku grupach słuchacza → liczone raz.
- Brak własnego głosu w każdym wyjściu.
- Weryfikacja wektorów współczynników na losowych konfiguracjach (fuzz):
  wyjście grafu == wyjście docelowe, a koszt ≤ koszt nieoptymalny.
- Test audio end-to-end: znane sygnały na wejściach → oczekiwane próbki na
  wyjściach (przez `Mixer`/`Subtractor`).
- Rekonfiguracja w trakcie działania: brak dziury i brak podwójnego ticku przy
  podmianie.

## 8. Decyzje

- Jedno odejmowanie na wyjście: `y = P − N`, obie strony to sumy dodatnie.
  Bez `Subtractor`a wielowejściowego i bez łańcuchów odejmowań.
- `Mixer` z wagami: układ publikowany całym wektorem `Entry{input, weight}`
  (`publish(span)` kopiuje do puli 3 slotów w Mixerze, należącej do wątku
  sterującego; zero alokacji przy zmianie), RT tylko czyta i potwierdza wersję;
  niszczenie wyłącznie na wątku sterującym po potwierdzeniu; `weight(x)`,
  `synced()`, `version()`/`seenVersion()` do weryfikacji; cykle sprawdza moduł
  drzewa.
- Podmiana grafu: gdy gotowy final, albo 100 ms (config) po pierwszej
  niezastosowanej zmianie; graf przejściowy nigdy na piechotę (§4).
- Przeliczanie przyrostowe: tylko zmienione wyjścia, węzły współdzielone po
  zbiorze składników, licznik odwołań.
- Zmiana w trakcie optymalizacji: anulowanie + ponowne użycie gotowych węzłów.
- Głębokości drzewa nie optymalizujemy (jeden wątek, liczy się suma operacji).
- Głośności są na razie globalne (per urządzenie), nie per trasa.
- Bez priorytetów (np. broadcast przyciszający grupy).

## 9. Na przyszłość

- **Głośność per trasa:** współczynniki ≠ 1 w wektorach. Wtedy węzły przestają
  być zbiorami — pary w kroku 6 muszą mieć zgodne współczynniki, a `Mixer`
  dostaje wagi wejść.
- **Miksowanie na kilku rdzeniach:** wtedy liczy się najdłuższa ścieżka w
  drzewie, więc doszłaby optymalizacja głębokości (krok 7: drzewa zbalansowane
  zamiast płaskich sum).
- **Priorytety / ducking:** np. broadcast przycisza grupy. To modyfikacja
  w czasie (zależna od sygnału), a nie stała struktura sum — raczej osobny
  węzeł na wyjściu niż część tej optymalizacji.

## 10. Otwarte pytania

1. **Ponowny wybór wariantów po kroku 6.** Krok 4 wybiera wariant każdego
   wyjścia, zanim powstaną sumy częściowe. Po kroku 6 może się okazać, że
   wyjście, któremu wybrano wariant nieoptymalny, byłoby tańsze w wariancie
   globalnym, bo jego składniki zdążyły już powstać jako wspólne węzły dla
   innych wyjść (albo odwrotnie). Pytanie: czy powtarzać kroki 4–6, dopóki
   łączny koszt spada? Daje to mniej operacji, ale wydłuża przeliczenie (§4).

## 11. Plan: jakość dźwięku i voice isolation

Status: plan, nie zaimplementowane.

### Kontekst: co robi Riedel Bolero (publicznie)
- **Kodek BV32** (BroadVoice32): 16 kHz, 32 kbit/s, ramka 5 ms (80 próbek),
  bez lookahead. Pasmo audio beltpacka 200 Hz – 7 kHz (−3 dB).
- **ADR** (Advanced DECT Receiver): odporność radia na wielodrogowość — poprawa
  łącza, nie przetwarzanie dźwięku.
- **Bramka szumów sterowana VAD/VOX** (opisana w instrukcji Bolero 3.1):
  mikrofon idzie do systemu tylko przy wykrytym głosie.
- **Adaptive VOX** (wg użytkownika; w znalezionych publicznych materiałach
  Riedla nieopisany): próg VOX dopasowuje się do hałasu otoczenia.
- **Headset Echo Suppression** (wg użytkownika; w znalezionych publicznych
  materiałach Riedla nieopisane): tłumienie przecieku dźwięku ze słuchawki do
  mikrofonu.
- Brak udokumentowanej redukcji szumu ML / „voice isolation”.

Porównanie z nami: L16 16 kHz (pasmo do 8 kHz) w chunkach 2,5 ms — szersze
pasmo i krótsza ramka niż BV32, za to 256 kbit/s zamiast 32 kbit/s. Kodek
zostaje (decyzja), przewagę budujemy na przetwarzaniu sygnału.

### Ograniczenia (decyzje)
- **Budżet dodatkowej latencji: 2,5 ms** na cały tor przetwarzania.
  Wyklucza to typowe NS na ramkach 10 ms i więcej (RNNoise, WebRTC NS,
  DeepFilterNet) — zostają metody przyczynowe, próbka po próbce albo na
  chunku 2,5 ms, z opóźnieniem grupowym rzędu 1–2 ms.
- **Hybrydowo:** na beltpacku wszystko, co się da; na serwerze to, co wymaga
  widoku wielu źródeł.
- **Beltpack: ESP32-C5** — jeden rdzeń RISC-V do 240 MHz, 384 KB SRAM, bez
  wbudowanego PSRAM, Wi-Fi 6 dwupasmowe, **bez FPU** → cały tor
  stałoprzecinkowo (Q15/Q31). Gotowy AFE Espressifa (ESP-SR:
  NS/VAD/AGC/AEC) nie jest oficjalnie wspierany na C5.
- **Słuchawki zamknięte**, ale echo słuchawkowe i tak trzeba tłumić: przy
  głośnym odsłuchu, słuchawkach jednousznych (typowych w interkomie) albo
  nieszczelnym nauszniku dźwięk ze słuchawki przecieka do mikrofonu, a
  pozostali słyszą własny głos z opóźnieniem całej pętli. Droga echa jest
  lokalna (nausznik + bufory I2S), krótka i stała — bez opóźnienia sieci.
- Każdy blok **wyłączalny**, wszystkie parametry w structach configu
  (zasada projektu), z walidacją i testami granic.

### Beltpack — tor mikrofonu (kolejność w torze)
| # | blok | co daje | latencja | uwagi |
|---|---|---|---|---|
| 1 | filtr górnoprzepustowy (biquad, ~100 Hz) | usuwa dudnienie, szum obsługi, wiatr | ~0 | trywialny |
| 1a | **Headset Echo Suppression** — część liniowa: krótki adaptacyjny filtr NLMS (np. 64–128 współczynników = 4–8 ms przy 16 kHz) z referencją = sygnał wysyłany do słuchawki (miks z serwera, **bez** sidetone), odejmowany od mikrofonu próbka po próbce | usuwa przeciek słuchawki do mikrofonu, zanim trafi do pozostałych | 0 | ~2 M MAC/s przy 128 współczynnikach — realne stałoprzecinkowo na C5; detektor double-talk zamraża adaptację, gdy mówi użytkownik |
| 1b | Headset Echo Suppression — tłumik resztkowego echa: per pasmo banku filtrów z kroku 2, tłumi to, co zostało po 1a (nieliniowość przetwornika, zmiana szczelności nausznika) | dobija echo nieliniowe | 0 (współdzieli bank filtrów kroku 2) | głębokość tłumienia i progi w configu; łagodnie przy double-talk, żeby nie ciąć mowy |
| 2 | redukcja szumu na niskolatencyjnym banku filtrów (8–16 pasm IIR, wzmocnienie Wienera / spectral subtraction per pasmo, estymacja szumu z minimum statystyk) | szum stacjonarny (wentylatory, klimatyzacja, szum sceny) | ~1–2 ms (opóźnienie grupowe filtrów) | podejście jak w aparatach słuchowych; główna „voice isolation” w budżecie |
| 3 | **adaptive VOX/VAD**: próg = estymowany poziom szumu (minimum statystyk z kroku 2) + margines; decyzja z energii pasm mowy (np. 300 Hz–3,4 kHz) ponad progiem, z histerezą (osobny próg otwarcia i zamknięcia) i czasem hold | sterowanie bramką i DTX; nie otwiera się od samego hałasu sceny ani od echa słuchawki, a w cichym otoczeniu łapie cichy głos | 0 (bez lookahead) | estymacja szumu i energie pasm liczone już w kroku 2; śledzenie szumu tylko, gdy VOX zamknięty (żeby mowa nie podnosiła progu); margines, histereza, hold, tempo adaptacji i limity progu (min/max) w configu |
| 4 | bramka / ekspander z miękkim narastaniem i opadaniem | cisza między wypowiedziami | 0 | jak Bolero, ale łagodniejsza (ekspander zamiast twardego cięcia) |
| 5 | AGC (follower obwiedni) | wyrównany poziom różnych osób | 0 | wolne stałe czasowe, brak pompowania |
| 6 | limiter mikrofonu | brak przesterów przy krzyku | 0 (bez lookahead) lub ≤ 1 ms lookahead w budżecie | |
| 7 | **DTX**: brak wysyłki przy zamkniętej bramce | mniej pasma i mniej szumu w miksie | 0 | wymaga weryfikacji z jitter bufferem (przerwa > `resyncChunks` → idle i ponowne zakotwiczenie) |

Suma: ≤ 2,5 ms (głównie bank filtrów w kroku 2).

### Beltpack — tor słuchawki
- **Sidetone:** własny głos z mikrofonu prosto do słuchawki, lokalnie, ~0 ms,
  głośność w configu (przy zamkniętych słuchawkach ważne dla komfortu).
  Sidetone **nie wchodzi** do referencji echa (1a): jest skorelowany z mową
  użytkownika, więc filtr wyciąłby mu jego własny głos. Jego przeciek do
  mikrofonu to opóźnienie ~0 (lekkie zabarwienie, nie echo) — dlatego limit
  wzmocnienia sidetone w configu, żeby nie doszło do sprzężenia.
- **Limiter ochrony słuchu** na wyjściu (szczyt i ewentualnie średni poziom).

### Serwer — miks
- **Automikser (gain sharing w stylu Dugana):** przy wielu otwartych źródłach
  przycisza nieaktywne, tak że suma wzmocnień jest stała. Przy 128 wejściach
  daje więcej niż bramki na beltpackach (resztkowy szum się nie sumuje). 0 ms.
  Wpina się jako wagi/węzeł przed sumami z §2 — do zaprojektowania razem z
  drzewem.
- **Normalizacja głośności per źródło** (globalna, zgodnie z §8).
- **Miękki limiter na wyjściu** przed `toL16`: przy sumie wielu głośnych
  źródeł łagodne ściśnięcie zamiast twardego przycięcia (trzasku).

### Poza budżetem 2,5 ms (na później, jeśli budżet się zmieni)
- NS/voice isolation ML (RNNoise ~10 ms, DeepFilterNet ~20 ms+, WebRTC NS ~10 ms).
- PLC (maskowanie strat) zamiast ciszy — dziś strata = cisza (decyzja).
- Kodek (Opus CELT 2,5 ms) lub wyższe próbkowanie L16.

### Fazy wdrożenia
1. **Uprząż pomiarowa (host):** nagrania mowy + hałas sceny, metryki
   (STOI, PESQ lub DNSMOS), pomiar latencji każdego bloku, testy deterministyczne.
2. **Bloki proste na hoście:** HPF, AGC, limiter, bramka/ekspander, VAD —
   w C++ stałoprzecinkowo, z testami; ten sam kod potem na ESP32-C5.
3. **Bank filtrów + NS:** projekt filtrów pod 1–2 ms opóźnienia, ocena
   metrykami na uprzęży, strojenie parametrów.
3a. **Headset Echo Suppression:** NLMS + detektor double-talk + tłumik
   resztkowy na banku filtrów; na uprzęży nagrania przecieku (różne słuchawki,
   głośności, jedno-/dwuuszne), metryka ERLE (tłumienie echa w dB) i brak
   uszkodzeń mowy przy double-talk.
4. **ESP32-C5:** pomiar CPU (z Wi-Fi w tle) dla całego toru 16 kHz; decyzja
   o liczbie pasm.
5. **DTX** + test współpracy z jitter bufferem.
6. **Serwer:** automikser, normalizacja, miękki limiter.
7. **Sidetone i limiter ochrony słuchu** na beltpacku.

Status: lista technologii do sprawdzenia, bez implementacji na tym etapie.

### Decyzje
- ESP32-C5 nie ma FPU → stałoprzecinkowo.
- Adaptive VOX z alternatywnym **trybem ręcznym** (stały próg) w configu.
- Wi-Fi (ile beltpacków na AP) i miejsce automiksera w drzewie — do ustalenia
  później, nie blokują planu.

### Otwarte pytania
1. Metryki akceptacji: po czym uznajemy, że blok poprawia dźwięk (np. o ile
   ma wzrosnąć STOI/PESQ przy danym SNR, ile dB tłumienia echa)?
2. Headset Echo Suppression: jakie słuchawki docelowo (jedno-/dwuuszne,
   impedancja, maksymalna głośność)? Od tego zależy długość filtru i głębokość
   tłumienia.
