// Copyright 2023-2027 LandscapeCombinator. All Rights Reserved.

#pragma once

#include "Engine/DeveloperSettings.h"
#include "ConcurrencySettings.generated.h"

UCLASS(config=Engine, meta=(DisplayName="Landscape Combinator"))
class CONCURRENCYHELPERS_API UConcurrencySettings : public UDeveloperSettings
{
	GENERATED_BODY()

public:
	UConcurrencySettings()
	{
		CategoryName = "Plugins";
	}

	static FString GetTemporaryFolder();

#if WITH_EDITOR
	virtual void PostEditChangeProperty(FPropertyChangedEvent& PropertyChangedEvent) override;
#endif

	UPROPERTY(config, EditAnywhere, Category = "LandscapeCombinator", meta=(DisplayPriority = "0", ToolTip="Folder to hold the downloaded and processed files (default: the engine's Intermediate folder)"))
	FString TemporaryFolder = "";

	UPROPERTY(config, EditAnywhere, Category = "LandscapeCombinator", meta=(DisplayPriority = "1000", DisplayName="Game Thread Work Budget Per Tick (Seconds)"))
	float GameThreadWorkBudgetPerTickSeconds = 0.005f;

	UPROPERTY(Config, EditAnywhere, Category = "LandscapeCombinator", meta = (ClampMin = "1.0"))
	float DownloadTimeoutSeconds = 100.f;

	UPROPERTY(Config, EditAnywhere, Category = "LandscapeCombinator", meta = (ClampMin = "1.0"))
	float ContentLengthTimeoutSeconds = 10.f;
};
