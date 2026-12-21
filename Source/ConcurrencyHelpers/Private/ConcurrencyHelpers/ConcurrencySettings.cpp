// Copyright 2023-2027 LandscapeCombinator. All Rights Reserved.

#include "ConcurrencyHelpers/ConcurrencySettings.h"
#include "ConcurrencyHelpers/LogConcurrencyHelpers.h"

#include "GenericPlatform/GenericPlatformFile.h"
#include "HAL/PlatformFileManager.h"
#include "Misc/App.h"
#include "Misc/Paths.h"
#include "Misc/ScopeLock.h"

namespace
{
	FCriticalSection GTemporaryFolderLock;
	FString GCachedTemporaryFolder;

	FString ResolveTemporaryFolder(const FString& ConfiguredFolder)
	{
		IPlatformFile& PlatformFile = IPlatformFile::GetPlatformPhysical();
		if (!ConfiguredFolder.IsEmpty())
		{
			const FString FullPath = FPaths::ConvertRelativePathToFull(FPaths::ProjectDir(), ConfiguredFolder);
			if (PlatformFile.CreateDirectoryTree(*FullPath)) return FullPath;
			UE_LOG(LogConcurrencyHelpers, Warning, TEXT("Could not create the temporary folder '%s', falling back to Intermediate folder"), *FullPath);
		}

#if WITH_EDITOR
		if (!FApp::IsEngineInstalled())
		{
			const FString EngineIntermediate = FPaths::ConvertRelativePathToFull(FPaths::EngineIntermediateDir());
			if (PlatformFile.CreateDirectoryTree(*(EngineIntermediate / TEXT("LandscapeCombinator")))) return EngineIntermediate;
		}
#endif

		const FString ProjectIntermediate = FPaths::ConvertRelativePathToFull(FPaths::ProjectIntermediateDir());
		PlatformFile.CreateDirectoryTree(*ProjectIntermediate);
		return ProjectIntermediate;
	}
}

FString UConcurrencySettings::GetTemporaryFolder()
{
	FScopeLock Lock(&GTemporaryFolderLock);
	if (GCachedTemporaryFolder.IsEmpty())
	{
		GCachedTemporaryFolder = ResolveTemporaryFolder(GetDefault<UConcurrencySettings>()->TemporaryFolder);
	}
	return GCachedTemporaryFolder;
}

#if WITH_EDITOR
void UConcurrencySettings::PostEditChangeProperty(FPropertyChangedEvent& PropertyChangedEvent)
{
	Super::PostEditChangeProperty(PropertyChangedEvent);
	FScopeLock Lock(&GTemporaryFolderLock);
	GCachedTemporaryFolder = ResolveTemporaryFolder(TemporaryFolder);
}
#endif
