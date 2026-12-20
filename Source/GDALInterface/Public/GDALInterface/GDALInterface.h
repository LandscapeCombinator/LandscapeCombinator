// Copyright 2023-2027 LandscapeCombinator. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "DynamicMesh/DynamicMesh3.h"

THIRD_PARTY_INCLUDES_START
#include "gdal.h"
#include "gdal_priv.h"
#include "gdal_utils.h"
#include "gdal_alg.h"
#include "cpl_vsi.h"
#include <ogr_api.h>
#include <ogrsf_frmts.h>
THIRD_PARTY_INCLUDES_END

using namespace UE::Geometry;

struct FPointList
{
	TArray<OGRPoint> Points;
	TMap<FString, FString> Fields;
};

struct FPolygonizeParameters
{
	bool bMatchColor = false;
	double MinValue = 0;
	double MaxValue = 0;
	FColor Color = FColor::Black;
	int Tolerance = 0;
	double MinAreaM2 = 0;
	double SimplifyPixels = 0;
};

#define LOCTEXT_NAMESPACE "FGDALInterfaceModule"

class GDALINTERFACE_API GDALInterface
{
public:
	static bool SetWellKnownGeogCRS(OGRSpatialReference &InRs, FString CRS);
	static bool HasCRS(FString File);
	static bool SetCRSFromFile(OGRSpatialReference &InRs, FString File, bool bDialog = true);
	static bool SetCRSFromDataset(OGRSpatialReference &InRs, GDALDataset* Dataset, bool bDialog = true);
	static bool SetCRSFromEPSG(OGRSpatialReference &InRs, int EPSG);
	static bool SetCRSFromUserInput(OGRSpatialReference &InRs, FString CRS, bool bDialog = true);
	static bool GetCoordinates(FVector4d& Coordinates, GDALDataset* Dataset);
	static bool GetCoordinates(FVector4d& Coordinates, FString File);
	static bool GetCoordinates(FVector4d& Coordinates, TArray<FString> Files);
	static OGRCoordinateTransformation *MakeTransform(FString InCRS, FString OutCRS);
	static bool Transform(OGRCoordinateTransformation* CoordinateTransformation, double *Longitude, double *Latitude);
	static bool Transform2(OGRCoordinateTransformation* CoordinateTransformation, double *xs, double *ys);
	static bool ConvertCoordinates(double *Longitude, double *Latitude, FString InCRS, FString OutCRS);
	static bool ConvertCoordinates2(double *xs, double *ys, FString InCRS, FString OutCRS);
	static bool ConvertCoordinates(FVector4d& OriginalCoordinates, FVector4d& NewCoordinates, FString InCRS, FString OutCRS);
	static bool ConvertCoordinates(FVector4d& OriginalCoordinates, bool bCrop, FVector4d& NewCoordinates, FString InCRS, FString OutCRS);
	static bool ConvertCoordinates(FVector4d& OriginalCoordinates, bool bCrop, FVector4d& NewCoordinates, OGRSpatialReference InRs, OGRSpatialReference OutRs);
	static bool GetPixels(FIntPoint &Pixels, FString File);
	static bool GetMinMax(FVector2D &MinMax, TArray<FString> Files);
	static bool HasValuesBelow(const FString &File, double Threshold);
	static bool ConvertToPNG(FString SourceFile, FString TargetFile, int MinAltitude, int MaxAltitude, int PrecisionPercent, bool bHideNoDataFlag);
	static bool ConvertToPNG(FString SourceFile, FString TargetFile, bool bHideNoDataFlag);
	static bool ChangeResolution(FString SourceFile, FString TargetFile, int PrecisionPercent, FString ResamplingMethod);
	static bool Translate(FString SourceFile, FString TargetFile, TArray<FString> Args, TArray<FString> OpenOptions = {});
	static bool Warp(FString SourceFile, FString TargetFile, FString InCRS, FString OutCRS, bool bCrop, int NoData);
	static bool Warp(TArray<FString> SourceFiles, FString TargetFolder, FString InCRS, FString OutCRS, bool bCrop, int NoData);
	static bool Warp(FString SourceFile, FString TargetFile, TArray<FString> Args);
	static bool Merge(TArray<FString> SourceFiles, FString TargetFile, bool bStrict = false);
	static bool AddGeoreference(FString InputFile, FString OutputFile, FString CRS, double MinLong, double MaxLong, double MinLat, double MaxLat, TArray<FString> OpenOptions = {});
	static FString GetColorInterpretation(const FString &File);

	static bool ReadColorsFromFile(FString File, int &OutWidth, int &OutHeight, TArray<FColor> &OutColors);
	static bool ReadHeightmapFromFile(FString File, int& OutWidth, int& OutHeight, TArray<float>& OutHeightmap);

	static TMap<FString, FString> FieldsFromFeature(OGRFeature* Feature);
	/* bToWGS84: transforms the geometries from the CRS of their layer to WGS84. Bounds4326 (South, West, North, East), if not null, crops the layers to this WGS84 box. */
	static TArray<FPointList> GetPointLists(GDALDataset *Dataset, TSet<FString> &AlreadyHandledFeatures, bool bAddSinglePoints = false, bool bToWGS84 = false, const double* Bounds4326 = nullptr, bool bExteriorRingsOnly = false, TSet<FString>* OutSkippedFeatures = nullptr, bool bPolygonsOnly = false);
	static void AddPointList(OGRLineString* LineString, TArray<FPointList> &PointLists, TMap<FString, FString> &Fields);
	static void AddPointList(OGRPoint* Point, TArray<FPointList> &PointLists, TMap<FString, FString> &Fields);
	static void AddPointLists(OGRMultiLineString* MultiLineString, TArray<FPointList> &PointLists, TMap<FString, FString> &Fields);
	static void AddPointLists(OGRPolygon* Polygon, TArray<FPointList> &PointLists, TMap<FString, FString> &Fields, bool bExteriorRingsOnly = false);
	static void AddPointLists(OGRMultiPolygon* MultiPolygon, TArray<FPointList> &PointLists, TMap<FString, FString> &Fields, bool bExteriorRingsOnly = false);
	
	static void XYZTileToEPSG3857(double X, double Y, int Zoom, double &OutLong, double &OutLat);
	static void EPSG3857ToXYZTile(double Long, double Lat, int Zoom, int &OutX, int &OutY);

	static GDALDataset* PolygonizeRaster(const TArray<FString>& Files, const FString& DefaultCRS, const double* Bounds4326, const FPolygonizeParameters& Parameters);
	static GDALDataset* LoadGDALVectorDatasetFromFile(const FString &File);
	static GDALDataset* LoadGDALVectorDatasetFromQuery(FString Query, bool bIsUserInitiated);

	static TSharedPtr<OGRMultiPolygon> LoadPolygonsWGS84(const FString& Source, bool bOverpassQuery = false, bool bIsUserInitiated = true);
	static bool IntersectsBoxWGS84(OGRGeometry* PolygonsWGS84, double West, double East, double South, double North);
	static bool MaskOutsidePolygons(const FString& SourceFile, const FString& TargetFile, OGRGeometry* PolygonsWGS84, bool& bOutFullyInside);

	static bool ExportMesh(const FDynamicMesh3 &Mesh, const FString &File);
	static bool ExportPolygons(const TArray<TArray<FVector>> &PointLists, const FString &File);
	static bool WriteHeightmapDataToTIF(const FString& File, int32 SizeX, int32 SizeY, uint16* HeightmapData);

	static TArray<FString> GetFeatureIds(const TMap<FString, FString>& Fields);

	// returns false if feature was already there, and true otherwise
	static bool AddFeature(TSet<FString> &AlreadyHandledFeatures, const TMap<FString, FString>& Fields, TArray<FString>* OutIds = nullptr);
	static bool AddFeature(TSet<FString> &AlreadyHandledFeatures, OGRFeature *Feature);

	static bool IsInFeatureSubset(OGRFeature* Feature, int32 SubsetCount, int32 SubsetIndex);

	/* Sets a WGS84 spatial filter on Layer if Bounds4326 (South, West, North, East) is not null. OutToWGS84 receives a transformation from the layer CRS to WGS84 (free it with OGRCoordinateTransformation::DestroyCT), or nullptr if the layer has no CRS. Returns false if the transformation could not be created. */
	static bool PrepareLayerForWGS84(OGRLayer* Layer, const double* Bounds4326, OGRCoordinateTransformation*& OutToWGS84);

	static bool RasterizeGeometry(OGRGeometry* Geometry, int Resolution, TArray<FColor>& OutColors, int& OutWidth, int& OutHeight, FColor BurnColor);
	static bool RasterizeGeometryMask(OGRGeometry* Geometry, double MinX, double MaxX, double MinY, double MaxY, int Width, int Height, TArray<uint8>& OutMask, bool bAllTouched, int Supersampling = 1);
};

#undef LOCTEXT_NAMESPACE
