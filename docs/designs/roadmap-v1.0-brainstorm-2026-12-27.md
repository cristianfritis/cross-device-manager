# Brainstorm de cierre de alcance: devmgr 1.0

**Fecha:** 2026-12-27 · **Estado:** investigación / propuesta de roadmap, no aprobación de implementación  
**Baseline:** rama `feat/diag-views`, HEAD `b9ace09` (archivo de diag-views). Versión declarada `0.6.0-beta.2`.  
**Método:** lectura del árbol de trabajo, backlog, OpenSpec vigente, contratos PAL, daemon, CLI, documentación y pipeline; investigación con Firecrawl de alternativas y documentación primaria. No se ejecutó devmgr, ni pruebas de hardware, ni se instalaron paquetes. No se tocaron archivos existentes. El árbol contiene 49 archivos versionados modificados y archivos no rastreados; no consolidar ni revertir trabajo ajeno.

## Decisión ejecutiva

**Construir el gestor de dispositivos que sirve para diagnosticar, corregir y recuperarse de problemas, sin convertirse en una suite de overclock, administración remota o inventario empresarial.** Linux nativo con GUI (Qt), TUI (FTXUI), CLI y daemon privilegiado acotado; Windows con inventario explícitamente de solo lectura. El diferenciador es reunir evidencia por dispositivo, explicar los problemas y ofrecer una recuperación verificable. No competir por número de sensores ni por cantidad de botones.

Una 1.0 sensata no requiere hacer todas las funciones de la tier A. Requiere cerrar todas las S y las puertas de release elegidas. Recomiendo 1.0 con Linux estable y Windows read-only si se completa su empaquetado y validación; si no, declarar Linux 1.0 y Windows preview, sin afirmar soporte estable de Windows.

## 1. Hecho / pendiente: no repetir investigación

| Subsistema | Evidencia local | Estado observado |
| --- | --- | --- |
| Inventario Linux | `platform/linux/src/udev_device_enumerator.cpp`, `udev_device_mapper.cpp` | Enumeración PCI/USB/platform/virtio, IDs, propiedades, driver, padre y hotplug; no inventario exhaustivo de clases funcionales. |
| Vista por driver/bus, búsqueda | `core/src/device_grouping.cpp`, `app/src/device_list_vm.cpp`, `cli/src/cli.cpp`, archive `2026-12-26-diag-views` | Implementado y archivado; no volver a proponer como feature nueva. |
| Windows | `platform/windows/src/cfgmgr_device_enumerator.cpp`, `windows_device_mapper.cpp`, `docs/COMPATIBILITY-POLICY.md` | Inventario, eventos, estado/problem code capturado, información de sistema. GUI/CLI; no mutaciones, módulos, firmware, snapshots; CLI 1607+, GUI 1809+ según política del repo. |
| Control Linux | `platform/linux/src/sysfs_device_controller.cpp`, `daemon/src/request_processor.cpp`, `daemon/src/enforcement_service.cpp` | USB authorized, bind/unbind, persistencia del deshabilitado, libkmod, polkit y guardas. La escritura exitosa no demuestra el estado efectivo. |
| Actualizaciones | `platform/linux/src/fwupd_update_provider.cpp`, `cab_resolver.cpp`, `dkms_status_provider.cpp`, README Phase 6 | fwupd D-Bus, instalación con archivo local, progreso, metadatos, DKMS informativo; descargas externas e instalación de drivers de distribución no son una sola operación. |
| Snapshots | `daemon/src/snapshot_service.cpp`, `state_store.cpp`, `snapshot_store.cpp`, `core/src/snapshot_diff.cpp`, CLI | Estado propio de devmgr, preview/diff/historial, integridad y 1a/1b recuperación cerrados. No es backup completo del hardware o firmware. B20 pendiente. |
| GUI/TUI polish | `openspec/changes/gui-tui-native-polish/tasks.md`, `docs/DESIGN.md`, cambios sin commit | 27 tareas marcadas hechas; las marcas no sustituyen evidencia de tests contra un commit final. Preservar. |
| Paquetes / entrega | `.github/workflows/{ci,release}.yml`, packaging, BETA-TESTING.md | deb/rpm/tarball, checksums, minisign, SBOM, attestation, CI Windows build/test; release Windows no aparece como asset en el flujo actual. No verifiqué releases/firmas ejecutando descargas. |

### Hallazgos que cambian el orden

1. **B20 es un gate de 1.0**, no una feature opcional. El brief de recuperación fija el commit point en `replaceAll` después de modprobe writeback y re-enable; `SnapshotService::restore` actual (líneas 154–180) escribe state antes de esos pasos. Verificar/implementar el contrato existente como cambio propio; pruebas de interrupción en cada frontera y recuperación explícita de config parcial. No afirmar que las dos slices cerradas cubren B20.
2. **Resultado deseado vs estado observado.** `viaAuthorized`, `disableViaUnbind`, `enableViaProbe` devuelven tras escribir; verificar que el estado real converge antes de mostrar éxito. Distinguir desconexión, transición, fallo y estado desconocido; no intentar una segunda mutación a ciegas.
3. **Guardas incompletas no equivalen a permiso.** `critical_device_guard.cpp` protege root, boot, único teclado/puntero y módulos con dependencias. `linux_criticality_prober.cpp` expande slaves de dm/md, pero errores de resolución pueden omitir hechos; no contiene comprobación explícita de ruta de administración de red ni todos los dispositivos de almacenamiento montados. Auditar vacíos/unknown, dependencias y carreras de hotplug; no asumir que una lista vacía significa ausencia de riesgo. El mismo guard debe proteger GUI/TUI, CLI y enforcement.
4. **Linux Active puede no significar operativo.** Mapper asigna Active a casi todo salvo USB deauthorized. Drivers ausentes, interfaces sin controlador, inconsistencia y estados de energía necesitan hechos independientes; un hub/nodo virtual/builtin no es necesariamente una avería. Windows ya obtiene problem codes pero el mapper reduce varios a Error genérico.
5. **Backlog del 2 de diciembre es histórico.** diag-views y 1b ya están cerrados; Type/Connection/Resource, diag-hardware/kmsg/follow siguen pendientes. No interpretar las estimaciones antiguas como métricas nuevas. El trabajo de polish está en curso sin commit; primero cierre y revisión independiente.
6. **Consola de rescate:** CLI tiene lista/show, snapshot list/history/create/diff/restore/delete; no un doctor de backend o lista de módulos integral. La autorización de consola pura es una limitación histórica. El diagnóstico debe funcionar sin GUI/daemon cuando sea posible; no habilitar mutaciones sin una autorización real.
7. **Security status con semántica explícita.** LinuxSystemInfo::query actualmente usa bool para Secure Boot y la ausencia de variable se representa como false. Distinguir deshabilitado, no aplicable, desconocido/restringido antes de añadir HSI o UEFI. No convertir ausencia de evidencia en diagnóstico positivo/negativo.

## 2. Benchmark externo (documentación de proyectos, no pruebas comparativas)

| Referente | Aporte observado | Qué adoptar / no copiar |
| --- | --- | --- |
| [QLinuxDeviceManager](https://github.com/birdie-github/QLinuxDeviceManager) | Árbol físico, por tipo/driver, virtuales, logs de sesión, detalle de PCIe, NPU, USB-C/USB4, red, almacenamiento, audio, pantallas, reportes offline con redacción, web loopback de solo lectura. | Taxonomía, vistas, informes; no copiar su enorme catálogo ni workload Vulkan para 1.0. |
| [LDM](https://github.com/getldm/linux-device-manager) | Categorización funcional, dedup por sysfs, compuestos USB, detalle lazy/caché, logs por identidad no por driver compartido, read-back de acciones, paquetes Arch/DEB/RPM. | Priorizar observación verificada y logs correlacionados, no arrancar toda UI como root. |
| [linux-devmgmt](https://github.com/actuallyaridan/linux-devmgmt) | UI Qt; acciones via pkexec, DKMS y datos dependientes de pacman, Nix/Arch. | UX familiar, adaptadores opcionales; evitar acoplar core a una distro. |
| [LinMan](https://github.com/lolren/linman-linux-device-manager) | Inventario por subsistemas; EDID/DMI, hotplug y capacidades con root. | Enriquecimiento pasivo, preferir cuentas sin privilegios y polkit por acción. |
| [hw-probe](https://github.com/linuxhw/hw-probe) | Inventario, diagnóstico y comparación de hardware/logs; opción de compartir probes. | Informe local y comparaciones de hardware; no subida por defecto ni diagnóstico basado solo en bases comunitarias. |
| [Windows Device Manager](https://learn.microsoft.com/en-us/windows-hardware/drivers/install/device-manager-error-messages) | Problem codes específicos, estado de dispositivo, driver; [PnPUtil](https://learn.microsoft.com/en-us/windows-hardware/drivers/devtest/pnputil-command-syntax) ofrece capacidades cuya disponibilidad cambia con versión. | Exponer estado/problem code nativo, acciones solo donde PAL + guardas lo soporten; no prometer mutación de Windows. |
| [fwupd HSI](https://fwupd.github.io/libfwupdplugin/hsi.html) | Modelo de atributos de seguridad del host. | Reutilizar hechos/procedencia de fwupd y mostrar unknown; no crear score de seguridad propio ni modificar protecciones. |

## 3. Tier list priorizada

Impacto (I), esfuerzo relativo (E) y riesgo de sistema (R), escala 1–5. La puntuación orientativa dentro de cada tier es **I×2 − E − R**; seguridad/release son gates aunque el score sea bajo. Las cifras son estimaciones de diseño, no horas ni resultados medidos. Estado: P = parcial, D = diseñado, N = no encontrado en el inventario leído, V = verificación pendiente de lo implementado. L = Linux; W = Windows; X = común. Cada fila corresponde a un cambio potencial e incluye señal de aceptación.

### S — requisito de lanzamiento

| ID | Feature | Estado · plataforma | I/E/R · score | Criterio mínimo |
| --- | --- | --- | --- | --- |
| S01 | Cerrar polish, deuda de documentación, establecer baseline y gates de CI nativa | V · X | 5/2/1 · 7 | Revisar diff existente y evidencias; clean commit, CTest + capturas/teclado, Windows CI y prueba nativa declarada. |
| S02 | Crash-safe restore B20 y recuperación de interrupciones | D · L | 5/4/5 · 1 | Reusar contrato del brief Goldfish; cada frontera de crash, reinicio + rerun, conservación de evidencia y snapshot de seguridad original. No prometer rollback de firmware. |
| S03 | Estado real tras acciones, timeouts y guardas de dependencias | P · L | 5/4/5 · 1 | Resultado success solo con confirmación de estado; desconexión/host desconocido/operación bloqueada/estado parcial con mensajes distintos. Mock y VM desechable exclusivamente. |
| S04 | Topología canónica y dedup funcional + hotplug fiable | P · X | 5/3/2 · 5 | Padre, interfaz, controlador y función no confundidos; clones, dispositivos desaparecidos, ráfagas de hotplug y selección estable. No borrar endpoints legítimos. |
| S05 | Diagnóstico estructurado: driver/estado, PCIe efectivo, IOMMU, códigos Windows | D/P · X | 5/3/1 · 6 | `diag-hardware` ya diseñado. Evidencia por campo; casos GPU inactiva, driver builtin, controlador no vinculado, problema Win nativo y unknown. Ninguna escritura. |
| S06 | Logs por dispositivo bajo demanda + error explicable | D · L | 5/3/2 · 5 | `diag-kmsg` con identidad exacta, boot/cursor, límite de volumen, pérdida de registros visible, polkit sin prompts al iniciar; redactar antes de exportar. No ampliar privilegios globalmente sin revisión. |
| S07 | CLI doctor/recovery, capacidades y paridad de diagnóstico | P · X | 5/3/2 · 5 | Estado daemon/API/capacidad/permiso, sin elevar para inventario; códigos de salida y JSON estables; mensajes accionables aun sin daemon/GUI, nunca ocultar fallos de autorización. |
| S08 | Release qualification/rollback de paquete, pruebas de instalación y plataforma | P · X | 5/4/2 · 4 | Paquetes firmados reales, matrices de upgrade/downgrade e instalación sin estado perdido; Linux OpenRC+systemd y Windows solo lectura con artefacto empaquetado si se afirma soporte estable. |

### A — diferenciadores recomendados para 1.0 (seleccionar 3–5, no todos)

| ID | Feature | Estado · plataforma | I/E/R · score | Criterio mínimo |
| --- | --- | --- | --- | --- |
| A01 | Árbol por tipo y conexión + mostrar dispositivos internos/virtuales | D/P · X | 5/3/1 · 6 | Clasificación multifuente y fallback Other/unknown; navegar padre/hijo; reproducibilidad de agrupación GUI/TUI/CLI. Distinguir función de bus. |
| A02 | Informe de soporte offline (JSON/Markdown y opcional HTML) | N/P · X | 5/2/1 · 7 | Vista previa, redacción por defecto de serial/MAC/SSID/UUID/hostname/rutas sensibles; escape literal, sin subir red; parcialidad manifestada, sin logs crudos por defecto. |
| A03 | Inventario histórico y diff hardware/kernel/driver/firmware | N · X | 5/3/1 · 6 | Esquema independiente de snapshots de estado restaurables; alta/baja/cambio/unknown, identidad ambigüa explícita, fechas/versión/fuente, retención local voluntaria. No restaurar hardware ni importar una política. |
| A04 | Telemetría pasiva hwmon (temperatura, alimentación, ventiladores) | N · L | 4/3/1 · 4 | API libsensors/lecturas acotadas sin escribir; unidad, label, timestamp, fuente y unknown. Lazy y refresco solo visible; no asumir sensor por número. |
| A05 | Almacenamiento: salud ATA/NVMe, temperatura y desgaste | N · L | 5/3/2 · 5 | UDisks2/native backend opcional, datos caché con edad, no despertar discos dormidos por defecto, no selftests ni cambios. Separar atributos vendor-specific, normalizar solo semántica demostrada. |
| A06 | Energía y wakeup/rfkill **información** (no controles) | N · L | 4/2/1 · 5 | Leer active/suspended, autosuspend, bloqueo software/hardware; atributo ausente o permisos != false. Sin cambiar valores. |
| A07 | USB-C / PD / USB4 / Thunderbolt y docks | N · L | 4/3/1 · 4 | Puertos/partners/roles/enlace/estado de seguridad bajo ABI; no deducir topología física a partir de número de nodos. No autorización de dispositivos ni cambio de roles. |
| A08 | ¿Qué driver sirve? Candidatos locales, módulo builtin, dependencias, firmware ausente con evidencia | P · L | 5/3/1 · 6 | Complementa diag-hardware, consulta libkmod/modalias y metadatos del paquete si disponible; no instalar drivers ni inferir fallo por ausencia de coincidencia. |
| A09 | Timeline local de hotplug y diagnóstico con seguimiento opcional | D/P · X | 4/3/2 · 3 | Separar connect/disconnect de error; reutilizar cursor diag-kmsg, límites, cancelación y retención explícita; no recoger logs indefinidamente. |
| A10 | Información sistema/arranque y postura HSI opcional | P · X/L | 4/2/1 · 5 | Secure Boot desconocido vs disabled, firmware/boot mode, TPM/virtualización si plataforma lo publica; no volcar UEFI ni tocar seguridad. |
| A11 | UX de acciones: preview de impacto, dependencias, razón de autorización, copy técnico | P · L/X | 4/2/2 · 4 | Un modelo semántico común, UI nativa, preview no equivale a promesa de ejecución; recomprobar al confirmar. No introducir botón de force. |
| A12 | CLI útil sin escritorio: módulos, updates/status, eventos y reportes de lectura | P · L/X | 4/2/1 · 5 | Lectura con interfaces PAL; textos/JSON versionados, códigos de salida y pruebas de no-daemon/unsupported. No ampliar escritura CLI antes de S02/S03. |

### B — post-1.0 o 1.0 solo si pasa una sonda pequeña

| ID | Feature | Estado · plataforma | I/E/R · score | Criterio |
| --- | --- | --- | --- | --- |
| B01 | EDID/monitores, GPU capacidades, vídeo/media, NPU/accelerators | N · L/W según backend | 4/3/1 · 4 | Display activo vs capacidad anunciada, driver/ABI y datos no disponibles. No benchmarks, stress, toggles ni documentación inferida de marketing. |
| B02 | CPU/cache/topología, DMI/RAM resumidos, batería/cargador | P · X/L | 3/3/1 · 2 | Mostrar datos de OS/firmware con fuente y ausencia; DMI no prueba la topología física ni frecuencia real. |
| B03 | Red y Bluetooth read-only (nl80211, ethtool, BlueZ) | N · L | 4/3/2 · 3 | Link/estado/driver, redacción SSID/MAC, sin escaneo forzado ni lectura de secretos. |
| B04 | Audio / cámara / input read-only | N · L | 3/4/2 · 0 | Topología y capacidades, correlación por identidad; no captura de audio/cámara/teclas. |
| B05 | Reglas de modprobe propias reversibles | D/P · L | 4/3/4 · 1 | Solo después S02/S03, política explícita y alcance, rollback de configuración y reboot claramente diferenciado; nunca editar config de terceros. |
| B06 | Acciones de runtime PM/wakeup/rfkill | D/N · L | 4/3/4 · 1 | Evaluación separada después de read-only; no modificar fans, firmware, BIOS, seguridad ni aplicar perfiles globales. |
| B07 | Hardware IDs locales versionados, caché/importación offline | P · X | 3/2/1 · 3 | Provenance/licencia y hash; preservar nombre raw, no resolver por similitud sin evidencia; actualización opt-in. |
| B08 | Soporte Arch/Nix/Gentoo y ARM64 donde CI/paquetes soporten | P · L | 3/3/2 · 1 | No prometer distribución/arquitectura sin prueba instalada; conservar deb/rpm/tarball primero. |
| B09 | Restore y diff en modo escenario / reporte de acciones no destructivo | P · L | 4/3/2 · 3 | Reutilizar preview existente: explicar cambios por dispositivo/config y no ejecutarlos; diagnosticar no es backup real. |
| B10 | Plugins declarativos de campos de diagnóstico | N · X | 3/4/3 · -1 | Solo esquema de datos allowlist, sin código remoto, shell/arbitrary paths o permisos implícitos. Diferir hasta que haya 3 backends con necesidad común real. |

### C — explorar después de 1.0

| ID | Idea | I/E/R · score | Motivo |
| --- | --- | --- | --- |
| C01 | Vista de recursos PCI/IRQ y perfil avanzado completo | 3/4/1 · 1 | Útil a técnicos; complejidad de traducción y no es requisito para diagnosticar fallos comunes. |
| C02 | Web UI local read-only o lectura remota por túnel | 3/4/3 · -1 | Qt/TUI/CLI cubren el objetivo; superficie de autenticación adicional. Nunca exponer daemon privilegiado en la red. |
| C03 | macOS IOKit read-only | 3/5/2 · -1 | Nuevo PAL y runner de CI; no retrasar Windows y Linux. |
| C04 | Windows write-path / gestión de drivers | 4/5/5 · -2 | Política actual la prohíbe hasta criticality prober y modelo de privilegios real. Solo propuesta futura, no parte de 1.0. |
| C05 | Actualización de metadatos/descarga oficial fwupd desde UX | 3/4/4 · -2 | Preferir integración con mecanismo oficial y consentimiento, no descargar/instalar binarios arbitrarios; sin rollback de firmware. |
| C06 | Driver DB comunitaria y links de soporte OEM | 3/3/2 · 1 | Datos externos variables; solo consulta opt-in y enlaces verificables, nunca instalación automática. |
| C07 | Comparación de varios equipos y gestión de inventario | 3/4/2 · 0 | Importar reportes locales versionados primero; no inventario remoto ni sincronización obligatoria. |

### D — no incorporar a la línea 1.x sin redefinir el producto

* Overclock/undervolt, BIOS/EC/fans, escritura directa de UEFI, modificación de Secure Boot, PCI passthrough/ASPM y rescan agresivo, auto-reset de controladores. Pueden comprometer disponibilidad o integridad; no son diagnósticos pasivos.
* Auto-update indiscriminado de drivers, scripts de terceros, "reparar todo", ejecución arbitraria como root, perfiles que restauren firmware.
* Daemon de control remoto, agentes multi-host privilegiados, cuenta/cloud obligatorio, telemetría de uso por defecto.
* Capturar pantalla, input, cámara o audio para inventario; tests de estrés, SMART destructivo o auto-benchmarks al iniciar.

## 4. Dependencias y bundles de ingeniería

**Lote 0 / congelar base (S01):** cerrar gui-tui-native-polish de forma independiente; documentar estado archivable, repetir CI sin alterar pruebas. No añadir features a ese change. Verificar prerelease y assets publicados.

**Lote 1 / seguridad y recuperación (S02–S03):** utilizar recovery program 2 ya diseñado; antes de cualquier verbo nuevo. Probar con inyección de fallo, mocks/umockdev y VM desechable. Las guardas diferencian evidencia incompleta, amenaza de desconexión y autorización. Separar status solicitado de status medido. El resultado no permite degradar la seguridad de operaciones actuales.

**Lote 2 / diagnóstico base (S04–S06 + A08):** completar diag-hardware; consolidar topología/identidad con fixtures de nodo raíz, hijos omitidos, interfaces compuestas y dispositivos con serial clonado. Kernel log snapshot y después, si resulta necesario, follow como cambio independiente. Códigos de Windows y clasificación de diagnóstico no deben introducir parsing de rutas fuera de PAL.

**Lote 3 / experiencia y herramientas (S07 + A01/A02/A03/A11/A12):** reducir pasos para entender el problema y enviar un reporte. Mi selección 1.0 sería A01, A02, A03, A08 y una porción de A12. A11 se integra como criterio de las acciones existentes, no como proyecto de UI separado. Extender DetailDocument compartido, no duplicar lógica en Qt/FTXUI.

**Lote 4 / lecturas opcionales:** sonda A04/A05/A06/A07. I/O fuera del hilo UI, tiempo/presupuesto por lector, caché con fecha, no dependencias requeridas para inventario básico. Elegir máximo 1–2 si hay margen y fixtures fiables. Postergar B01–B04 para 1.1.

**Lote 5 / release S08:** versión/contratos, soporte estable medido, test fresh install/remove/upgrade, reproducibility, SBOM/signature, release notes y manual de recuperación. No imponer fechas ni cambiar la versión en este brainstorm.

## 5. Experimentos y quality gates (criterios propuestos; no mediciones)

| Experimento | Método | GO / NO-GO |
| --- | --- | --- |
| E0 baseline | Enumerar por CLI/GUI/TUI sobre fixture fijo; medir startup, refresh, RSS, P50/P95 y latencia de hotplug; no utilizar número de casos como prueba funcional | Baseline versionado; comparaciones misma build/fixture. Inventario sin nuevos backends no debe empeorar materialmente (propuesta: p95 <=1.10×). |
| E1 integridad | Mocks/VM: interrupción controlada en cada frontera del restore, errores de I/O, permisos y datos corruptos/too-new | 100% conservación de evidencia; no éxito falso; rerun converge bajo contrato; no ampliar guardas por bypass. |
| E2 identidad | Golden fixture con USB compuesto, controladores duplicados, serial clonado, conexiones/aliases y hotplug; Windows fixture de devnodes | 0 aliases falsamente fusionados; 0 mutaciones sobre identidad ambigua; estado identificable. |
| E3 diagnóstico | Casos sintéticos por error de driver, ausencia de permiso, builtins, suspensión, log repetido de driver compartido, cursor perdido; PCIe idle vs capacidad | 0 error crítico inventado en control limpio; unknown explícito; cada diagnóstico cita fuente/timestamp; no elevar al inicio. |
| E4 export | Inyectar serial/UUID/MAC/SSID/rutas/hostname sintéticos y texto con HTML/script | 100% de canarios ocultos en export redacted; cero red/tráfico por export y cero HTML ejecutable de datos; revisión antes de compartir. |
| E5 inventario diff | Capturas sintéticas antes/después, campo desaparecido o desconocido, cambio de nombre, nodo movido, clon | Detección de diferencia real sin afirmar fallo si no hay dato; sin restore/import privilegiado. |
| E6 lectores | Ausencia de hwmon/UDisks/Type-C, sensores sin labels, dispositivo removido, disco en reposo; medir coste cold/warm | No bloquea UI, no writes, no polling oculto ni despertar discos por defecto; fallback sin backend y permiso visible. |
| E7 release | VM Linux systemd/OpenRC, distro mínima, upgrade/downgrade, daemon inaccesible; Windows GUI y CLI nativos, soporte etiquetado | CI, formatos, empaquetado y pruebas de instalación exactas; todos gates S con evidencia, sin waiver de seguridad. |

**Privacidad**: reports e inventario histórico locales, redacción on-by-default, vista previa y acción explícita de compartir. IDs técnicos pueden identificar máquina; no vender redacción como anonimización. No enviar datos del equipo a buscadores para el brainstorm.

**Restricción de usuario:** ninguna prueba sobre hardware real en esta investigación; no sudo, no escribir sysfs, EFI, BIOS, firmware, fans, PM o config del sistema. Las futuras pruebas de mutaciones necesitan aprobación específica y entorno aislado autorizado.

## 6. Contratos / decisiones recomendadas

* Mantener `ApiVersion` aditivo y `formatVersion` de snapshot; export de inventario con esquema separado. No transformar reportes en snapshots restaurables.
* Diferenciar **capacidad estática**, **disponibilidad runtime**, **autorización**, **estado observado**, **dato desconocido**; misma semántica GUI/TUI/CLI.
* Usar lectores PAL pluggable y tareas cancelables con resultados tipados. La navegación no espera todas las fuentes. Fallo de un backend informativo no convierte al daemon en caído.
* El valor de 1.0 no será "todo el hardware/control del mercado", sino confianza: un usuario puede encontrar un equipo, ver por qué está afectado, saber qué acción es válida y recuperarse de una acción propia.

## 7. Fuentes primarias adicionales (revisadas con Firecrawl, 2026-12-27)

- [API UDisks2 Drive.Ata](https://storaged.org/doc/udisks2-api/latest/gdbus-org.freedesktop.UDisks2.Drive.Ata.html): incluye propiedades de SMART y métodos activos; preferir lectura pasiva, no selftest, wake, standby, erase.
- [Kernel hwmon](https://docs.kernel.org/hwmon/sysfs-interface.html): escalas, labels y características dependen del driver/placa; libsensors preferible para interpretar valores correctamente.
- [Kernel USB Type-C](https://docs.kernel.org/driver-api/usb/typec.html) y [USB4/Thunderbolt](https://docs.kernel.org/admin-guide/thunderbolt.html): atributos de roles, partners y seguridad; usar únicamente lectura, no inferir puertos físicos a partir de enumeración.
- [Kernel PCI sysfs](https://docs.kernel.org/PCI/sysfs-pci.html), [ABI de pruebas Linux](https://docs.kernel.org/admin-guide/abi-testing-files.html): API dependiente de kernel y atributos; validar kernel soportado.
- [Windows status y problem code](https://learn.microsoft.com/en-us/windows-hardware/drivers/install/retrieving-the-status-and-problem-code-for-a-device-instance): el proyecto ya llama CM_Get_DevNode_Status; conservar código y explicación nativa sin traducirlo a una causa Linux ficticia.
- QLinuxDeviceManager y LDM: READMEs completos; linux-devmgmt/LinMan: excerpts de documentación pública. Afirmaciones de competidores no se han reproducido localmente. Una URL antigua de ABI PCI devolvió 404; no se usó como evidencia.

## 8. Decisiones para una segunda revisión (Goldfish)

1. ¿La 1.0 debe distribuir Windows como read-only estable o Linux estable + Windows preview? Mi preferencia: Windows estable read-only solo si hay artefacto y prueba nativa.
2. ¿Seleccionar A01/A02/A03/A08/A12 para 1.0 y diferir telemetría extensa? Recomiendo sí: foco en diagnóstico/rescate primero.
3. Antes de cualquier OpenSpec nuevo, revisar si la actual sesión de polish dejó pruebas Windows pendientes y reconciliar B20 con el contrato previo. No marcar tareas de B20 como hechas por aprobar este documento.

**Veredicto:** GO para revisión del roadmap. NO-GO para implementar todo el backlog como un solo change. No commits, no instalaciones, no pruebas de mutación, no cambio del worktree existente; el único artefacto nuevo previsto es este brief.
