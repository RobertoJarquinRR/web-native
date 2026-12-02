# Métricas y presupuesto

## Definiciones

| Métrica | Definición | Cómo se mide |
|---|---|---|
| **Install size** | `.exe` + assets (atlas, fuentes) | suma de archivos |
| **Engine size** | binario del runtime sin la DLL | tamaño del `.exe` |
| **Startup** | proceso → primer frame presentado | `--metrics` del runtime o wall externo |
| **RSS** | memoria residente pico | `psutil`/`GetProcessMemoryInfo` |
| **CPU frame** | tiempo de CPU por frame sin vsync | suma de layout + build + submit |
| **Layout** | tiempo de recalcular el árbol | `--report` R2 |
| **Offscreen render** | frame + readback + PNG | wall del proceso |
| **Input latency** | evento → frame visible | instrumentación futura |

## Metodología

- Windows 10 22H2 x64 (19045), Intel HD Graphics (D3D11 hardware, feature
  level 10.1; **sin** D3D12 ni Vulkan).
- Cada métrica: 10 runs, mediana y min/max.
- Reportar siempre el backend y si es hardware o WARP.
- Los números de WARP **no** son representativos de GPU real; se marcan.
- Los benchmarks viven en `benchmarks/` y escriben JSON + Markdown.

## Presupuesto fase 1

| Métrica | Objetivo | Baseline actual (D3D11 hardware) |
|---|---:|---:|
| Install size | ≤ 5 MB | ~0.30 MB (exe + atlas) |
| Engine size | ≤ 1 MB | 347 KB standalone / 348 KB embedded |
| Startup | ≤ 150 ms | 51 ms standalone / 110 ms app C# |
| RSS | ≤ 30 MB en hardware | 23.4 MB standalone |
| CPU frame | ≤ 2 ms | 0.15 ms standalone / 1.0 ms app C# |
| Layout 28 nodos | ≤ 0.5 ms | ~0.001 ms |
| Layout 100 nodos | ≤ 0.5 ms | por medir |
| Offscreen frame | informativo | 48–64 ms (readback+PNG) |

## Reglas de aceptación

1. Ninguna fase puede duplicar install size, startup o CPU frame sin justificación.
2. Si una feature rompe el presupuesto, se documenta y se decide.
3. Hardware vs WARP se reporta por separado.
4. El harness debe ser reproducible con un comando.
5. Los resultados se guardan con fecha, commit y backend.
6. **RSS se mide con el backend declarado.** El baseline de D3D11 hardware
   (23.4 MB) cumple el objetivo; WARP (~62 MB) queda como cota superior de
   software, no como objetivo.
7. El paquete es un `.exe` + atlas: no hay DLL de backend que redistribuir.

## Harness

`benchmarks/engine-metrics/` (fase 1):

- `measure.py`: ejecuta el motor, recolecta tamaños, startup, RSS, frame y
  layout. Solo mide R2: la rama R1 se retiró con el pipeline archivado.
- `baseline.json`: última medición.
- `BASELINE.md`: tabla legible + commit.
- No modifica el runtime; usa sus modos `--render`, `--frames`, `--report`.

## Nota sobre C#

El host C# AOT añade ~5–10 MB. Si el presupuesto se vuelve duro, C# queda como
validación de la ABI y el host de producción puede ser C/C++/Rust. La ABI no
cambia.
