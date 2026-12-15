# SPIRIT TUNE — protocolo de corpus vocal

## Objetivo

Este protocolo define cómo evaluar SPIRIT TUNE con voces humanas antes de activar PSOLA o un modo híbrido en la salida audible. Los tonos sintéticos sirven para comprobar invariantes matemáticos y regresiones; no prueban naturalidad, conservación de formantes ni comportamiento con consonantes.

El corpus debe permanecer privado y local. No subas grabaciones a un repositorio público. Usa únicamente voces propias o grabaciones para las que tengas permiso explícito de evaluación.

## Captura recomendada

Guarda los originales sin edición. Preferencia de captura: WAV PCM de 24 bits, 44.1 o 48 kHz, mono cuando sea posible. También conserva una toma estéreo si el uso previsto incluye voces estéreo.

- Una sola voz aislada, sin instrumental, reverb, delay, chorus, afinación previa, reducción de ruido ni compresión agresiva.
- Picos aproximados entre -12 y -6 dBFS; nunca permitir clipping.
- Mantén distancia y ganancia constantes dentro de cada serie.
- Registra el sample rate, profundidad, canales y cualquier cambio de micrófono o sala.
- Conserva una copia intacta del original; no normalices ni recortes silencios destructivamente.

## Tomas que debe cubrir el corpus

Haz tomas cortas y separadas para poder identificar cada comportamiento:

1. Vocales sostenidas (/a/, /e/, /i/, /o/, /u/) en registro bajo, medio y alto.
2. Notas suaves y fuertes en el mismo registro.
3. Vibrato natural lento y rápido, además de una nota recta sin vibrato.
4. Portamentos ascendentes y descendentes, lentos y rápidos.
5. Voz aireada/breathy y finales de frase que se apaguen gradualmente.
6. Voz creaky/fry y ataques con inicio suave.
7. Falsete o voz de cabeza, cuando forme parte del uso esperado.
8. Frases conectadas con cambios de nota, melismas y consonantes.
9. Frases con sibilantes (/s/, /sh/), fricativas y plosivas (/p/, /t/, /k/).
10. Silencios, respiraciones y pausas antes y después de frases.

Incluye varias repeticiones naturales; no fuerces una técnica vocal que no uses normalmente. Separa las tomas por cantante y condición, usando identificadores neutros como `voice_01`, no nombres personales.

## Anotaciones de referencia

Cuando sea posible, crea anotaciones independientes de la salida del plugin. Para evaluar detección de F0, marca los intervalos sonoros y la curva F0 de referencia con una herramienta de análisis de voz; revisa manualmente los errores de octava y los tramos ambiguos. Para evaluar la corrección musical, anota además la nota objetivo esperada.

Formato CSV sugerido, una fila por intervalo o punto temporal:

```csv
time_s,reference_f0_hz,voiced,expected_midi
0.000,0,0,
0.025,220.4,1,57
0.050,221.1,1,57
```

Usa `voiced=0` y `reference_f0_hz=0` para consonantes, respiración y silencio. No rellenes una referencia F0 durante un intervalo en el que no exista periodicidad clara. Si no hay anotación fiable, marca la toma como exploratoria y no la uses para calcular error absoluto de pitch.

## Métricas a registrar

### Seguimiento de pitch

- Error absoluto de F0 en cents: mediana, percentil 95 y distribución por tipo de voz.
- Porcentaje de frames sonoros detectados y falsos positivos durante consonantes/silencios.
- Errores de octava y tiempo que tarda el detector en recuperarse después de un ataque o una pausa.
- Estabilidad de la curva en notas sostenidas y conservación del vibrato/portamento intencional.

### PSOLA y futuro modo híbrido

- Continuidad de fase y de marcas de pitch en ventanas solapadas.
- Cobertura de granos y duración de huecos/rechazos.
- Error de F0 de salida respecto a la nota objetivo.
- Conservación de formantes y timbre, especialmente en vocales abiertas y registros extremos.
- Transitorios, sibilantes, respiraciones y consonantes: claridad y ausencia de repeticiones o borrones.
- Latencia total reportada al DAW, CPU media y peor bloque en el Mac objetivo.
- Transiciones PSOLA/Signalsmith: ausencia de saltos de nivel, fase o timbre al entrar y salir.

No se debe fijar una cifra de aprobación para formantes o naturalidad hasta tener una línea base representativa y escuchar los ejemplos. Los promedios globales tampoco deben ocultar fallos en una voz o fonema concreto.

## Comparación auditiva

Compara el original, Signalsmith y cualquier futuro modo PSOLA con el mismo fragmento, nivel de salida igualado y orden aleatorio. Evalúa por separado afinación, timbre, articulación, ruido, transitorios y musicalidad. Evita elegir una versión solo porque sea más fuerte o porque aplique una corrección más agresiva.

Registra sample rate, tamaño de bloque, configuración de key/scale, Retune Speed, Flex Tune, Tracking, Formant, Humanize y modo. Repite las pruebas con el mismo ajuste para que los cambios entre versiones sean comparables.

## Estructura local sugerida

```text
private-vocal-corpus/
  audio/
  annotations/
  notes/
  reports/
```

Este protocolo prepara la evaluación, pero no constituye un resultado de calidad. Hasta que se prueben grabaciones humanas en distintos registros y articulaciones, Signalsmith debe seguir siendo el único shifter audible y PSOLA debe permanecer aislado.


## Evaluador local de WAV

El repositorio incluye `tools/vocal-corpus-eval.cpp`, una herramienta offline que lee el WAV directamente en tu Mac y no sube el audio a GitHub ni a ningún servicio. Compílala sin JUCE ni dependencias externas:

```bash
clang++ -std=c++17 -O2 -Wall -Wextra -Wpedantic -Werror \
  tools/vocal-corpus-eval.cpp Source/PitchEngine.cpp \
  -o vocal-corpus-eval
```

Uso:

```bash
./vocal-corpus-eval take.wav take_reference.csv report.csv 9 minor 50
```

Los argumentos después del WAV son opcionales: CSV de referencia (o `-`), CSV de reporte por frame (o `-`), tonalidad (0=C … 11=B), escala (`major`, `minor` o `chromatic`) y Tracking (0–100). Ejemplo sin anotaciones:

```bash
./vocal-corpus-eval take.wav - report.csv
```

El lector acepta RIFF/WAVE PCM de 16/24/32 bits o IEEE float de 32/64 bits, de 1 a 8 canales y 8–384 kHz. En archivos multicanal selecciona el canal con mayor energía en lugar de promediar canales que podrían cancelarse en fase. La herramienta limita la entrada a 40 millones de muestras decodificadas para mantener acotada la memoria. Aplica el mismo diseño FIR de 63 taps y la misma reducción de frecuencia máxima de 24 kHz que usa el frontend de análisis en tiempo real; analiza ventanas de 1024 muestras con salto de 256.

El CSV de referencia usa las columnas `time_s,reference_f0_hz,voiced,expected_midi`. Los tiempos deben ser estrictamente crecientes; el evaluador asocia cada frame con la anotación más próxima a un máximo de 35 ms. Solo calcula error de F0 cuando ambos señalan voz. El reporte incluye pitch detectado, confianza YIN, nota objetivo, cobertura de anotación, falsos positivos/negativos, errores de octava y error absoluto de F0 en cents (mediana y percentil 95).

**Límite importante:** esta primera versión evalúa seguimiento de F0 y la decisión de nota objetivo del detector. No ejecuta el shifter ni mide la afinación de la señal de audio corregida, formantes o naturalidad. Es una herramienta de diagnóstico del detector para construir la línea base con voces reales, no una prueba automática de que el resultado suene profesional. El WAV y las anotaciones permanecen en tu equipo; conserva la carpeta `private-vocal-corpus/` fuera del repositorio.

## Renderizador offline del shifter Signalsmith

`tools/vocal-corpus-render.cpp` procesa un WAV local a través de Signalsmith con la misma configuración de ventana, intervalo y límite de brillo que usa `RealtimeTuner`. Mantiene uno o dos canales, compensa la latencia total reportada por Signalsmith al exportar y escribe WAV IEEE float32 a la misma frecuencia de muestreo y duración que la entrada.

Compilación recomendada desde la raíz del repositorio:

```bash
cmake -S . -B build -DBUILD_TESTING=ON -DCMAKE_BUILD_TYPE=Release
cmake --build build --target SpiritTune_VocalCorpusRenderer
```

Uso:

```bash
./build/SpiritTune_VocalCorpusRenderer take.wav take_shifted.wav 5
```

El argumento de transposición admite -24 a +24 semitonos; el parámetro opcional siguiente mueve el factor de formantes entre -12 y +12 semitonos. Por ejemplo:

```bash
./build/SpiritTune_VocalCorpusRenderer take.wav take_plus5.wav 5 0
```

Este es un render de Signalsmith aislado con una transposición global fija. **No reproduce el autotune completo de SPIRIT TUNE**: no ejecuta detección ni selección de notas, Flex Tune, retune smoothing, protección de consonantes, vibrato, portamento, ediciones del Pitch Editor ni la lógica de `RealtimeTuner`. Sirve para comparar y medir el comportamiento del shifter. El WAV de entrada nunca se escribe en GitHub; el renderer solo lee el archivo local que indiques.
