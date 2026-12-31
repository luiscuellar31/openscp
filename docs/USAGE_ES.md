# Cómo usar OpenSCP

[Read in English](USAGE.md)

Esta guía explica cómo se comporta OpenSCP una vez abierto: cómo moverse entre
carpetas, qué hacen las conexiones, las transferencias y la sincronización en
los casos poco habituales, y cómo obtener información de diagnóstico. El resto
de la documentación está en inglés:

- [Atajos de teclado](KEYBOARD_SHORTCUTS.md)
- [Cómo actualizar OpenSCP](UPDATES.md)
- [Compatibilidad de plataformas y protocolos](PLATFORM_COMPATIBILITY.md)

## La ventana

**Conectar** y **Desconectar** comparten el primer lugar de la barra principal.
**Subir** y **Descargar**, a su lado, copian lo seleccionado a la carpeta del
otro panel. Mientras uno de estos botones no se pueda usar, deja el puntero
encima para leer qué falta. La barra de abajo crea, renombra y elimina archivos
en el panel en uso: empieza por decir cuál es, y cada orden muestra la tecla que
hace lo mismo.

La franja sobre cada panel dice de quién son los archivos que muestra: de esta
computadora o del servidor, con tu cuenta en él. La izquierda, adonde van las
descargas, también dice cuánto espacio queda libre en su disco. El panel en uso
tiene su franja de color, azul para esta computadora y verde para un servidor, y
el otro la tiene gris. Buscar y abrir una ruta actúan en el panel en uso, sin
importar dónde esté el foco del teclado. La línea bajo cada panel cuenta lo que
contiene su carpeta y lo que está seleccionado. **Actualizar** vuelve a leer la
carpeta, por ejemplo para ver lo que cambió otra computadora en una carpeta de
red.

Mientras no te conectas, el panel derecho tiene tus sitios guardados. Haz clic en
uno, o pulsa `Intro` sobre él, para conectarte. **Otro servidor** conecta con uno
que no has guardado, y en **Administrar sitios** los añades, editas o eliminas.
**Abrir una carpeta local** usa el panel para otra carpeta de esta computadora, y
**Conectar a un servidor**, en la franja sobre ella, trae de vuelta los sitios.

Mientras se transfieren archivos, hasta tres de ellos aparecen bajo los paneles,
cada uno con su avance, su velocidad y el tiempo que falta, y con botones para
pausarlo o cancelarlo. Cuando una transferencia falla, o deja algo por revisar,
el motivo se queda ahí hasta que quites el aviso. **Ver transferencias**, a su
lado, abre la cola, igual que **Transferencias** en la barra principal: ahí están
todas. El número sobre ese botón dice cuántas faltan por terminar. **Ajustes →
General → Abrir la cola al añadir transferencias** hace que se abra sola.

La barra de estado conserva lo último que se hizo, cómo terminó y a qué hora, y
el motivo cuando falla. Deja el puntero encima para leer lo que no quepa. A su
derecha están el protocolo en uso, con un candado o con una advertencia si la
conexión no es segura, y el tiempo que llevas conectado. Una conexión que no es
segura también tiene su advertencia sobre los archivos del servidor.

Un clic derecho en los títulos de una lista muestra u oculta sus columnas. Los
nombres ocupan el espacio que dejan las demás. En un panel angosto, las fechas
se muestran sin su hora.

## Navegación por rutas

Cada panel presenta la ubicación actual como un campo de ruta convencional. Haz
clic en cualquier carpeta de la ruta para abrirla, o en la última, que es donde
estás, para mostrar el diálogo **Ir a la carpeta**. También puedes usar `Ctrl+L`
(`Cmd+L` también está disponible en macOS) o el atajo Abrir de la plataforma:
`Ctrl+O` en Linux y Windows y `Cmd+O` en macOS. En esta computadora, **Inicio**
al principio de una ruta es tu carpeta personal; el texto de ayuda de cada
carpeta tiene su ruta completa.

El diálogo permite escribir una ruta directamente y consultar las rutas
recientes y los favoritos del panel local o de la sesión remota seleccionada.
Consulta [Atajos de teclado](KEYBOARD_SHORTCUTS.md) para conocer todos los
atajos y cuándo dependen del panel activo.

Un panel local empieza en la carpeta personal. **Ajustes → General → Abrir las
últimas carpetas usadas al iniciar** hace que empiece donde estaba al cerrar
OpenSCP, o en la carpeta superior más cercana que siga existiendo.

## Conexiones

Cancelar una conexión o cerrar la ventana también cancela las solicitudes
pendientes de autenticación SSH y confirmación de huella. SSH prueba las
direcciones resueltas como hace Happy Eyeballs: si una no ha respondido en
250 ms, o rechaza la conexión, empieza la siguiente, alternando IPv6 e IPv4, y
todos los intentos comparten un límite de 20 segundos. La resolución de nombres
usa el sistema y puede tardar más, independientemente de ese límite TCP.

La primera vez que te conectas a un servidor SSH que no está en `known_hosts`,
OpenSCP muestra la huella de su clave y tú decides si confías en él. Con **Solo
servidores conocidos (estricto)**, en **Seguridad → Identidad del servidor** de su
conexión, se rechaza sin preguntar. **Ajustes → Seguridad** tiene la misma opción
para las conexiones que crees desde ese momento.

Se rechaza un servidor cuya clave cambió, también cuando ahora solo ofrece una
clave de otro tipo que la guardada. Si sabes por qué cambió, borra la clave
guardada con `ssh-keygen -R servidor`, o `ssh-keygen -R '[servidor]:puerto'` si
el puerto no es el 22, y conéctate de nuevo para comprobar la nueva huella.

## Borrado

En esta computadora, Eliminar mueve la selección a la Papelera. En **Ajustes →
General → Al eliminar en esta computadora** se puede elegir que sea definitivo.
Lo que la Papelera no acepta solo se borra para siempre después de una segunda
pregunta, que nombra hasta cinco elementos. Eso pasa en muchos discos de red,
con los enlaces en el Flatpak, y con los enlaces, las carpetas y los archivos de
solo lectura en el Snap. En un servidor, y en una sincronización, borrar siempre
es definitivo.

La pregunta nombra el elemento, o dice cuántos se borrarían y de qué carpeta. En
esta computadora, OpenSCP nunca borra, mueve ni reemplaza un disco completo, la
carpeta personal ni una carpeta que la contenga. Una carpeta con otro disco
montado dentro no va a la Papelera, y borrarla para siempre deja ese disco
intacto. Una carpeta que el sistema no permite borrar conserva todo su
contenido. Un borrado que tarda más de un segundo muestra su progreso, y
Cancelar lo detiene antes del siguiente elemento.

Un servidor puede mostrar un enlace como la carpeta a la que lleva, como la
`www` de muchos alojamientos web. Por FTP y SFTP, borrarlo borra solo el enlace,
y moverlo a esta computadora o cambiar los permisos de forma recursiva deja
fuera los archivos que hay detrás; una copia sí los incluye. Para moverlos,
elige la carpeta a la que lleva el enlace. WebDAV no distingue los enlaces, así
que ahí borrar y mover sí alcanzan esos archivos, igual que mover desde un
servidor FTP que oculta sus enlaces.

Mover también pregunta antes, desde cualquiera de los dos paneles, y dice el
origen y el destino. Al mover a otro disco, OpenSCP copia y después borra el
origen. Si otro programa añade o cambia algo ahí mientras tanto, la copia no lo
tiene, así que el origen se conserva entero. Una copia o un movimiento que no
puede leer algo falla y dice qué es, en vez de dejarlo fuera.

## Transferencias

Cuando un archivo ya existe en el destino, OpenSCP pregunta, e `Intro` lo omite.
**Ajustes → Transferencias → Cuando un archivo ya existe** puede responder por
las transferencias entre esta computadora y un servidor: omitirlo, copiar solo
lo que sea más reciente o conservar ambos, que añade un número al nombre del
archivo nuevo. Un movimiento deja en su sitio lo que omite. OpenSCP sigue
preguntando cuando un servidor no dice la fecha, en una sincronización y al
abrir un archivo remoto. Las subidas solo con SCP no pueden mirar antes, así que
reemplazan el archivo.

La misma página permite dejar fuera `.DS_Store`, `Thumbs.db` y `desktop.ini`,
que el Finder y el Explorador guardan en las carpetas que muestran, al subir una
carpeta. Mover una carpeta sí se los lleva, y un archivo elegido por separado se
sube siempre.

También puede mantener despierta la computadora mientras se transfieren archivos
o mientras una pregunta sobre ellos espera tu respuesta. La pantalla puede
apagarse igualmente, y cerrar la tapa o elegir Reposo funcionan como siempre. En
Linux lo hace el escritorio, a través de su portal (`xdg-desktop-portal`).

Y puede llamar la atención, en el Dock o en la barra de tareas, cuando las
transferencias terminan o se detienen mientras usas otra aplicación.

Las descargas locales rechazan los enlaces simbólicos en las carpetas
superiores del destino que el usuario puede modificar. Elige la carpeta física
de destino cuando la ruta de una descarga contenga un enlace.

Una transferencia escribe un archivo parcial, que se llama como su destino más
`.openscp-part`, y lo renombra cuando está completo. Las subidas por SCP clásico
no lo tienen, porque escriben directamente en el destino. OpenSCP 1.3.0 y
anteriores usaban `.part`, un nombre que también usan otros programas, así que
una transferencia que dejaron a medias empieza de nuevo y su archivo `.part` se
queda. Elimínalo si no lo necesitas.

Las descargas requieren archivos parciales regulares. Si la entrada con ese
nombre es una FIFO (tubería con nombre), la descarga informa de un error de E/S
local sin esperar a un lector ni reemplazar esa entrada. Elige otro destino o
revisa la entrada en conflicto antes de reintentar.

Las transferencias que comparten un destino o su archivo parcial se ejecutan en
serie. Los nombres locales que solo difieren en mayúsculas o normalización
Unicode también se ejecutan en serie, incluso en volúmenes que los distinguen.
Al eliminar una tarea con sus datos parciales, se conserva el archivo parcial
mientras otra tarea de la cola pueda reanudarse desde él, y no se borra nada de
las tareas terminadas.

Las subidas por SFTP conservan la fecha del archivo local, y un archivo que
reemplaza a otro conserva los permisos que ese tenía en el servidor. Los
servidores FTP y WebDAV deciden ambas cosas por su cuenta.

Al mover un archivo local al servidor en macOS y Linux, OpenSCP completa la
subida y conserva el origen local con una advertencia, como dice antes de
empezar. El borrado automático no puede excluir que otro proceso sustituya el
origen después de comprobarlo. Revisa la subida y el archivo local antes de
borrarlo manualmente; después, reintenta la tarea para completar la limpieza sin
repetir la subida. Tras reiniciar, la limpieza requiere revisión manual porque
ya no se dispone de la identidad original del archivo. En Windows, OpenSCP borra
el origen local después de la subida si no cambió: mantiene el archivo abierto
contra cambios mientras lo comprueba y lo borra. Al mover un archivo del
servidor a una carpeta local, OpenSCP borra el origen remoto en cuanto termina
la descarga. Si hay que reintentar ese borrado más tarde, solo lo hace mientras
el tamaño y la fecha del origen sigan coincidiendo con los de la copia
descargada.

## Sincronización

La sincronización resuelve una raíz local enlazada a su ruta física y rechaza
las carpetas enlazadas que haya debajo de esa raíz.

La sincronización nunca copia FIFOs, sockets ni dispositivos, y deja fuera los
nombres con barra invertida o caracteres de control, que las subidas también
rechazan. Un nombre que solo se diferencia de otro del lado contrario en
mayúsculas o normalización Unicode aparece como conflicto y no se copia ni se
borra.

Los enlaces del destino tampoco se siguen. Lo que el origen tiene con el nombre
de uno de esos enlaces, o dentro de él, aparece como conflicto y no se copia.
Para sincronizar la carpeta a la que lleva un enlace, ábrela primero en el
panel.

**Eliminar lo que no esté en el origen** solo propone borrar donde OpenSCP pudo
leer el origen y el elemento no está. Lo que en el origen queda detrás de un
enlace, en una carpeta que no se pudo leer o a demasiada profundidad se conserva
en el destino.

Un servidor FTP o SFTP puede mostrar un enlace como una carpeta. Cuando esa
carpeta está solo en el destino, esa opción borra el enlace y no los archivos a
los que lleva. WebDAV no distingue los enlaces, así que revisa lo que borraría
la vista previa.

## Diagnóstico

Estas variables de entorno opcionales ayudan a diagnosticar problemas:

- `OPENSCP_LOG_LEVEL=off|error|warn|info|debug`
- `OPENSCP_TRANSFER_INTEGRITY=off|optional|required`
- `OPENSCP_KNOWNHOSTS_PLAIN=1|0`
- `OPENSCP_FP_HEX_ONLY=1`
- `OPENSCP_ENV=dev|prod` selecciona el entorno de ejecución
- `OPENSCP_LOG_SENSITIVE=1` permite detalles sensibles de diagnóstico solamente
  junto con `OPENSCP_ENV=dev`
- `OPENSCP_ENABLE_INSECURE_FALLBACK=1` solo cuando la compilación lo permite

Los mensajes van a la salida de error estándar. En Windows, donde OpenSCP no
muestra consola, van también a la salida del depurador, que
[DebugView](https://learn.microsoft.com/sysinternals/downloads/debugview)
muestra al momento. Para guardarlos en un archivo, ábrelo desde PowerShell
guardando la salida de error en uno:

```powershell
$env:OPENSCP_LOG_LEVEL = 'debug'
Start-Process OpenSCP.exe -RedirectStandardError openscp.log
```

Los registros sensibles están deshabilitados por defecto y solo deberían
activarse temporalmente en un entorno de desarrollo controlado.
