# sitio_web/mapas (generado, fuera de git)

Esta carpeta la llena `Cloudcode/SAMATI_mapas/datos/descargar_mapa.ps1`:

- `samati.pmtiles`: fondo del mapa (OSM, ODbL, "© OpenStreetMap contributors"; basemap Protomaps). Por defecto la
  **península de Yucatán** (Quintana Roo + Yucatán + Campeche), bbox -92.50,17.80,-86.70,21.70, zoom 0–15, ~75 MB.
- `mapa_info.json`: ficha del mapa (región, build de Protomaps, **fecha de los datos de OSM**, tamaño).
- `fuentes/`: Noto Sans Regular/Medium/Italic (SIL OFL 1.1).
- `sprites/v4/dark*`: íconos del estilo dark de Protomaps.

El `.pmtiles` lo sirve la API en `/mapas/samati.pmtiles` (necesita Range → 206); fuentes y sprites los sirve el sitio.
Para actualizar o cambiar de región: ver `SAMATI_mapas/datos/README.md` (sección "Actualizar el mapa").
