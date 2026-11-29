# La Pauta Studio (v0.1)

DAW para Windows hecho con JUCE + CMake. Compila solo en GitHub (Actions) y entrega un `.exe`
que no necesita instalar nada más.

## Qué hace esta versión

- **Drivers y tarjetas de sonido:** WASAPI (compartido, exclusivo y baja latencia) y DirectSound.
  ASIO se activa si pones la ruta del SDK de Steinberg en `LAPAUTA_ASIO_SDK` (ver abajo).
  Botón **Audio**: eliges driver, tarjeta, frecuencia y tamaño de buffer.
- **Pistas:** volumen, pan, mute, solo, armado (R), nombre editable, medidores.
- **Buses de envío:** botón **+ Bus de envío** crea un bus nuevo vacío (fila morada) y deja su nombre listo para
  escribir (Reverb, Delay, Coro...; también con doble clic en el nombre). Botón **Env** de cada pista: elige la salida
  (Master o un bus) y muestra **un fader de envío por cada bus** (post-fader, "off" = sin envío). Los **buses también
  tienen Env**: pueden enviarle a otros buses (Voces -> Reverb -> Delay). Un bus no puede enviarse a sí mismo y
  no se permite ningún lazo (A -> B -> A): ese bus sale como "(lazo: no permitido)". El botón **X** elimina un bus
  y limpia todos los envíos que apuntaban a él. Se guarda en el proyecto (los proyectos viejos se abren igual).
- **Mezclador:** botón **Mezclador** (barra superior): una tira por pista y por bus (morado) con fader, pan, M/S,
  medidor y botón *Envíos*, más el Master. También tiene **+ Bus de envío**. Se mantiene sincronizado con las filas.
- **Selección con cuadro:** clic izquierdo en un espacio vacío de una pista y arrastra: se dibuja un cuadro y todos
  los audios que toque (en varias pistas) quedan seleccionados en **naranja**. Clic fuera = deseleccionar; clic en
  un audio = solo ese. Con varios seleccionados: arrastra uno para moverlos todos, **Supr** los borra, **Ctrl+B** los
  copia juntos, y cada acción es un solo paso de Ctrl+Z. (Un clic simple en vacío sigue moviendo el cursor.)
- **Timeline:** importar audio (WAV, AIFF, FLAC, OGG, MP3), mover clips con el mouse,
  clic derecho sobre un clip para dividir en el cursor o eliminar, zoom, regla de tiempo.
- **Grabación:** arma una pista (R) y pulsa Rec; graba WAV 24 bit en
  `Documentos/La Pauta Studio/Grabaciones` y compensa la latencia del dispositivo.
- **Plugins VST3 (efectos):** botón **Escanear plugins** analiza tu PC (con protección contra plugins que
  fallan), **Ver plugins** muestra el reporte, y en cada pista el botón **FX** añade, abre y quita plugins.
- **Proyectos:** Guardar / Abrir (`.lapauta`), con estado de los plugins.
- **Canal Master:** botón **FX Master** (arriba a la derecha, junto al volumen general) para añadir, abrir y quitar
  plugins en cadena (limitador, EQ de masterización...). Se aplican a toda la mezcla antes del volumen general
  y se guardan en el proyecto.
- **Tempo y rejilla:** campo **BPM** y lista **Rejilla** (libre, 1/1, 1/2, 1/4, 1/8, 1/16, 1/32 y tresillos 1/8 y 1/16).
  La regla muestra compases y tiempos; los clips, el cursor y el bucle se pegan a la rejilla (imán).
- **Herramientas (clic derecho o teclas V / H / C):** Selección (elige clips y coloca el cursor),
  **Mano** (arrastra el audio para ponerlo a tempo con el beat) y **Cortar** (divide el clip donde haces clic).
- **Bucle:** arrastra sobre la regla de tiempo para marcar la región, o clic derecho sobre un clip →
  "Bucle sobre este clip". El botón **Bucle** lo activa y desactiva. Se guarda en el proyecto.
- **Zoom:** Ctrl + rueda del ratón (se acerca hacia donde apunta el cursor) o los botones - y +.
- **Teclado:** Espacio = reproducir/parar, Inicio = volver al principio, **Supr** = borrar el clip seleccionado,
  **Ctrl+S** = guardar, Ctrl+Mayús+S = guardar como.
- **Fade in / Fade out:** cada clip tiene un cuadrito blanco en sus esquinas superiores: arrástralo hacia dentro para
  crear el fade (se ve la rampa naranja). También con clic derecho sobre el clip → Fade out / Fade in (0.25 a 4 s).
  Funciona al reproducir y se guarda en el proyecto. Al dividir un clip, cada mitad conserva su borde.
- **Recortar (trim) clips:** acerca el ratón al borde izquierdo o derecho de un clip (cursor de flechas ↔) y arrastra:
  se acorta sin dividirlo (con imán a la rejilla). Puedes volver a alargarlo después, porque el audio sobrante se recupera
  del archivo original. El recorte y las divisiones se guardan en el proyecto.
- **Mover un clip a otra pista:** con la herramienta Mano (H), arrastra el clip y suéltalo sobre otra pista:
  cambia de pista y conserva su posición en el tiempo (no se puede soltar sobre un bus).
- **Añadir pistas:** al final de las pistas hay una zona con un **+**: clic y eliges *Pista normal* o *Bus*
  (los botones + Pista / + Bus de arriba siguen funcionando).
- **Automatización (como Reaper):** botón **Auto** en cada pista y en el Master abre el panel de **Envolventes** con
  volumen, pan, mute y, de cada efecto, su Bypass (apagar/encender) y todos sus parámetros. *Activa* = se aplica,
  *Visible* = muestra su carril bajo la pista. En el carril: clic = punto nuevo, arrastrar = mover,
  clic derecho = borrar punto / todos / apagar / ocultar. El fader y el pan siguen funcionando como ajuste
  sobre la curva (trim). La fila **MASTER** está al final con su FX y su Auto.
- **Input FX (efectos de entrada):** en cada pista, el botón **Input FX** añade plugins que procesan tu voz
  *antes* de grabar: lo que se graba ya lleva los efectos (ej. EQ, compresor). Arma la pista con **R**; activa
  **Monitor** para oírte con los efectos mientras grabas (usa audífonos para que no haya acople). Se guarda en el proyecto
  y se compensa la latencia de esos plugins.
- **Grabar con Ctrl+R:** empieza a grabar (Ctrl+R otra vez = parar). Es lo mismo que el botón Rec.
- **Metrónomo:** barra inferior, botón **Metrónomo** (o tecla **M**) con su volumen. Suena al tempo (BPM) mientras se
  reproduce o graba; el primer tiempo de cada compás suena más agudo. No pasa por los efectos del Master.
- **Medidor RMS:** barra inferior, niveles RMS L/R del Master en dB (ventana de ~300 ms) con marca de pico.
- **Selección de tiempo y trabajar el audio en otro DAW:** mantén el **clic derecho** y arrastra sobre una pista para
  marcar un tramo (banda azul; Esc la quita). Con **Mayús + clic derecho** (al arrastrar, o sobre una selección ya hecha)
  se abre el menú de la selección:
  - *Exportar esta pista* o *todas las pistas*: crea un WAV con ese tramo (sin efectos ni fader) en
    `Documentos/La Pauta Studio/Exportados` y abre la carpeta para que lo arrastres a tu otro DAW.
  - *Traer audio trabajado en otro DAW*: eliges el WAV que renderizaste y vuelve a la pista, justo donde empezaba la selección.
  Un clic derecho sin arrastrar sigue abriendo el menú de siempre.
- **Copiar audio:** **Ctrl + clic izquierdo** sobre un clip y arrastra: se crea una copia (también puedes soltarla en otra pista). Si sueltas sin moverla no queda copia. **Ctrl+B** copia el clip seleccionado y lo pega justo después del original; pulsa otra vez para seguir copiando hacia adelante. Ambas son deshacibles con Ctrl+Z.
- **Deshacer / Rehacer:** **Ctrl+Z** deshace la última acción y **Ctrl+Y** (o Ctrl+Mayús+Z) la rehace. Cubre las
  acciones sobre los audios (mover, mover a otra pista, dividir, cortar, recortar, fades, borrar, importar, grabar)
  y los puntos de automatización. Guarda hasta 100 pasos. No cubre: fader, pan, mute y solo, ni añadir o quitar pistas.
  Quitar una pista o un plugin borra el historial, y al abrir otro proyecto empieza uno nuevo.
- **Posición de inicio del cursor:** donde pones el cursor estando detenido (clic en la regla o en una pista, Inicio) queda
  guardado como posición de inicio. **Play** suena desde ahí. **Stop**, **Play** otra vez mientras suena, o llegar al final
  (último clip + 1 s de cola) detienen y devuelven el cursor a esa posición. Si lo mueves con el audio sonando, solo salta
  y la posición de inicio no cambia.
- **Arrastrar audio desde el escritorio:** suelta uno o varios archivos (WAV, MP3, FLAC, OGG, AIFF) sobre la ventana:
  se crea una pista nueva por archivo, con la onda visible, a partir de la posición de inicio y lista para Play.
  Mientras arrastras se ve un marco azul, las pistas nuevas "fantasma" con el ancho real del audio y una línea en la posición de inicio.
- **PCs modestas:** render por software (no necesita GPU), runtime estático, sin dependencias.

## Cómo compilar

1. Sube esta carpeta a tu repositorio de GitHub.
2. Pestaña **Actions** → **Build Windows** → espera a que termine.
3. Descarga el artefacto `La-Pauta-Studio-Instalador` (el instalador `LaPautaStudio-Setup-0.1.0.exe`)
   o `La-Pauta-Studio-Windows` (solo el programa, sin instalar).

El instalador se crea con `installer.iss` (Inno Setup): instala en `Archivos de programa`, crea
accesos directos y un desinstalador. No instala plugins, solo el DAW.

Para ASIO: baja el SDK de ASIO de Steinberg y compila con
`-DLAPAUTA_ASIO_SDK=C:/ruta/ASIOSDK` (no se puede subir al repo por licencia).

## Límites de la v0.1 (hoja de ruta)

- Plugins: solo VST3 de **efectos** de 64 bits. Faltan instrumentos (MIDI), VST2 y puentes de 32 bits.
- Faltan: edición MIDI, modo de escritura de automatización (Arm), compensación de latencia de plugins (PDC), sidechain,
  deshacer/rehacer, exportar mezcla (render), metrónomo/tempo, lectura de audio por streaming
  (hoy el audio se carga en RAM, tope 400 MB por archivo).
- Si cambias la frecuencia de muestreo en **Audio**, guarda y vuelve a abrir el proyecto.
- La grabación es mono: usa la entrada elegida en el selector de cada pista (In 1..8).


## Ventana de FX, JSFX y exportación (sin compilar todavía)

- **Ventana de FX** (`UI.h`, clase `FxChainPanel`, abierta por `MainComponent::openFxChain`): botón ON/OFF por plugin, *Bypass All*, flechas ▲▼, arrastrar para reordenar, clic derecho → Reemplazar / Abrir / Subir / Bajar / Quitar.
- **Reemplazar**: `MainComponent::replaceInChain` → `Engine::replacePlugin` (mismo lugar y mismo bypass; los demás no se tocan).
- **Mover**: `Engine::movePlugin`. El de arriba procesa primero.
- **Lista de plugins** (VST3 + JSFX): `MainComponent::pickPlugin`. JSFX: `JSFX.h` (`jsfx::compileFile`, `JsfxProcessor::create`); también se arrastra un `.jsfx` sobre una pista.
- **Exportar** (botón *Exportar*): `ExportDialog` → `ExportJob` → `Engine::renderExport` (WAV 16/24 bit, 44100/48000 Hz, MP3 128/192/256/320 kbps vía Windows Media Foundation en `Mp3Writer.cpp`; toda la canción o selección; Master o stems).



## Colores de la interfaz e ícono

- Botón **Colores** (barra superior): 7 temas listos y colores libres para fondo, paneles, botones, acento, texto y audios. Se guardan en `%APPDATA%\LaPautaStudio\theme.xml` (`Theme` en `UI.h`, ventana `ThemeDialog`).
- Ícono: `Assets/icon.png` (ejecutable) y `Assets/icon.ico` (instalador y accesos directos). Para usar tu propio logo, reemplaza esos dos archivos con el mismo nombre.


## Pistas MIDI (piano roll, instrumentos VST, sampler)
- **+ Pista MIDI** (barra superior, o el "+" al final de las pistas). La pista MIDI no graba audio: lleva items MIDI.
- **Nuevo item MIDI:** doble clic en un espacio vacío de la pista, o clic derecho > "Nuevo item MIDI aquí (1/2/4 compases)". Doble clic en un item abre el **piano roll**.
- **Piano roll:** clic = crear nota, arrastrar = mover, borde derecho = alargar, clic derecho o Supr = borrar, teclado de la izquierda = escuchar notas. Rejilla 1/1 a 1/32, velocidad, longitud del item en compases, **Importar .mid** (loops MIDI), Ctrl+rueda = zoom, Mayús+rueda = desplazar, Espacio = Play.
- **Escala fija:** elige tonalidad y escala y activa **Fijar escala**: las notas que escribas o muevas se ajustan a la escala. "Ajustar notas a la escala" corrige las que ya están. Las filas fuera de la escala se ven más oscuras.
- **Instrumento VST:** botón FX de la pista MIDI > "+ Añadir FX" > "VST3 Instrumentos". El primer plugin que acepta MIDI suena con las notas.
- **Sonido / drum pack:** botón **Sonido**. Carga un sonido de tus librerías (suena en todo el teclado, cambia de tono con la nota) y/o sonidos sueltos por nota (drum pack): "+ Añadir sonidos..." o "Cargar carpeta...". Cada sonido se puede mover a la nota que quieras.
- Todo se guarda en el proyecto (.lapauta) y se exporta junto con el resto.
