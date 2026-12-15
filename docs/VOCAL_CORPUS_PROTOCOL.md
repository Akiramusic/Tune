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
