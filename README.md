# Landscape Combinator

![Landscape Picture of Entrevaux Village](Gallery/entrevaux.png?raw=true "Landscape Picture of Entrevaux Village")
![Landscape Picture with Road](Gallery/picture.png?raw=true "Landscape Picture with Road")
![Landscape Picture with Forests](Gallery/picture2.png?raw=true "Landscape Picture with Forests")

## Description

Landscape Combinator is an [Unreal Engine 5.8 plugin](https://www.fab.com/listings/1c53e98e-c39f-4812-9abf-04600410ab57)
for Windows and Linux that lets you create landscapes from real-world data in a few simple steps:

* Create landscapes from real-world heightmaps (with a basic landscape material to visualize them),
* Create landscape splines from [OSM](https://www.openstreetmap.org) data for roads, rivers, etc.
* Automatically generate buildings using splines representing buildings outlines in [OSM](https://www.openstreetmap.org),
* Add procedural foliage (such as forests) based on [OSM](https://www.openstreetmap.org) data.

When creating a landscape for a real-world location, the plugin will adjust its position and scale
correctly in a planar world. You can thus create several real-world landscapes of various resolution and
have them placed and scaled correctly with respect to one another. The plugin also has a blending feature
to modify the landscapes heightmap data to make the transition between different landscapes as
seamless as possible.

For more information, please refer to the [documentation](https://landscapecombinator.github.io/LandscapeCombinator/).

# Credit

Thanks to all these wonderful websites and software developers without which this plugin could not have been made!
Please check each website license when using their data.

Heightmap and Imagery Providers
-------------------------------

* [RGE ALTI® 1m France](https://geoservices.ign.fr/rgealti)

* [Elevation API IGN1m](https://elevationapi.com/)

* [swissALTI3D (©swisstopo)](https://www.swisstopo.admin.ch/en/geodata/height/alti3d.html)

* [Viewfinder Panoramas](http://viewfinderpanoramas.org/)

* [Litto 3D Guadeloupe](https://diffusion.shom.fr/litto3d-guad2016.html)

* All the WMS servers such as IGN, SHOM, USGS, etc.

* [Mapbox](https://www.mapbox.com/)

* [MapTiler](https://www.maptiler.com/)

* [NextZen](https://www.nextzen.org/)

* [Canopy Height Maps v2](https://registry.opendata.aws/dataforgood-fb-forestsv2/) by Meta and World Resources Institute (WRI), 2026, source imagery © 2016 [Vantor](https://vantor.com/product/vivid/mosaic/) ([CC BY 4.0](https://creativecommons.org/licenses/by/4.0/))

* [ESA WorldCover](https://esa-worldcover.org/) 10 m 2021 v200, © ESA WorldCover project 2021 / Contains modified Copernicus Sentinel data (2021) processed by ESA WorldCover consortium ([CC BY 4.0](https://creativecommons.org/licenses/by/4.0/)), [doi:10.5281/zenodo.7254221](https://doi.org/10.5281/zenodo.7254221)

* [AWS Terrain Tiles](https://registry.opendata.aws/terrain-tiles/)

* [EOX Sentinel-2 cloudless](https://s2maps.eu/) by EOX IT Services GmbH, contains modified Copernicus Sentinel data

* [USGS The National Map](https://www.usgs.gov/the-national-map-data-delivery) (3DEP elevation, topographic maps and imagery)

* [USGS Astrogeology](https://astrogeology.usgs.gov/) for the Moon, Mars and other planetary bodies

* [NASA GIBS](https://www.earthdata.nasa.gov/gibs) (Blue Marble)

* [Infraestructura de Datos Espaciales de Uruguay (IDEuy)](https://www.gub.uy/infraestructura-datos-espaciales/) for the Uruguay imagery

* [Geoscience Australia](https://elevation.fsdf.org.au/) for the Australia LiDAR 5m

* [AHN](https://www.ahn.nl/), served by [PDOK](https://www.pdok.nl/), for the Netherlands DTM

* [Instituto Geográfico Nacional](https://pnoa.ign.es/) for the Spain MDT 5m

* [Città Metropolitana di Napoli](https://sit.cittametropolitana.na.it/) for the Napoli LiDAR DTM


Data for Splines and Procedural Foliage
---------------------------------------

* [OSM](https://www.openstreetmap.org)

* [Overpass API](https://overpass-api.de/)


GDAL
----

* [GDAL](https://gdal.org/) for all heightmaps transformations (MIT License).


EPSG
----

* [EPSG.io](https://epsg.io/map#srs=4326) to obtain coordinates on a map.


StraightSkeleton
----------------

* [StraightSkeleton](https://github.com/akashskypatel/StraightSkeleton) implementation to build hip and gable roofs.
