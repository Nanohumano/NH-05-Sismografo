# NH-05 Sismógrafo

Detector de terremotos para la **M5Stack Tab5** (ESP32-P4), por **NANOHUMANO LABS**.

Una sola app con tres cosas:

- **SISMO** — un sismógrafo de verdad usando el acelerómetro **BMI270** que lleva dentro la Tab5: dibuja el sismograma en vivo, mide el nivel de agitación y el pico (PGA), y da una **alerta visual** (borde rojo parpadeante) y **sonora** (sirena por el altavoz) cuando detecta una sacudida.
- **REGISTRO** — cada sacudida detectada se guarda con su **hora** y su **pico en mg** en la tarjeta SD (`eventos.csv`), así que el historial queda aunque apagues la Tab5. La pestaña lo muestra ordenado, lo más reciente primero.
- **MAPA** — mapa de terremotos recientes, con cuatro zooms:
  - 🌍 **Mundo** — últimas 24 h, M2.5+ ([USGS](https://earthquake.usgs.gov/)), con los continentes.
  - 🇪🇺 **Europa** — últimos 21 días, M3+ ([EMSC](https://www.seismicportal.eu/)), con Italia, Grecia, Turquía y Escandinavia.
  - 🇪🇸 **España** — últimos 30 días, M2+ (EMSC).
  - 🏝️ **Baleares** — últimos 90 días, M1.5+ (EMSC), con Mallorca, Menorca, Ibiza y Formentera dibujadas.

> USGS no cataloga los terremotos pequeños de Europa, por eso los zooms de España y Baleares usan datos del **EMSC** (centro euro-mediterráneo). Ninguno necesita clave de API.

## Capturas

| Sismógrafo local | Mundo |
|---|---|
| ![SISMO](sismo.png) | ![Mundo](mundo.png) |

| Europa | España |
|---|---|
| ![Europa](europa.png) | ![España](espana.png) |

| Baleares | |
|---|---|
| ![Baleares](baleares.png) | |

## Hardware

- **M5Stack Tab5** (ESP32-P4 + ESP32-C6, pantalla 1280×720, acelerómetro BMI270).
  - 🛒 [Ver la M5Stack Tab5 en Amazon.es](https://www.amazon.es/s?k=M5Stack+Tab5&tag=nanohumanolab-21) *(enlace de afiliado)*

No hace falta soldar ni comprar nada más: el sensor ya viene en la placa.

## Software

Es una app **PAPP v2** para el [ESP32_P4_Launcher](https://github.com/Nanohumano), no un sketch de Arduino. Se compila y se despliega con las herramientas del launcher:

```bash
# compilar
python build.py sismografo
# desplegar y ejecutar en la Tab5 (ajusta el puerto COM)
python build.py --deploy COM7 sismografo
```

Queda instalada en `/sd/apps/NH Labs/sismografo/` y aparece en el menú del launcher.

### Archivos

| Archivo | Qué es |
|---|---|
| `main.c` | La app completa (sismógrafo + mapas + alertas + registro). |
| `version.txt` | Versión de la app. |
| `world_map.h` | Costas del mundo simplificadas. |
| `europe_map.h` | Costa fina de Europa. |
| `iberia_map.h` | Costa fina de Iberia + Baleares. |

## Créditos de datos

- Terremotos: **USGS Earthquake Hazards Program** y **EMSC / seismicportal.eu**.
- Costas: **[Natural Earth](https://www.naturalearthdata.com/)** (dominio público), simplificadas.

## Aviso

El BMI270 es un acelerómetro de móvil: detecta sacudidas fuertes o cercanas (un golpe, un camión, un terremoto fuerte de la zona), pero **no** terremotos lejanos o pequeños. El mapa es informativo; no es un sistema de alerta oficial.

## Licencia

MIT — © NANOHUMANO LABS. Ver [LICENSE](LICENSE).

---

🤖 Generated with [Claude Code](https://claude.com/claude-code)
