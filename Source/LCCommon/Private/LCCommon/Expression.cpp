// Copyright 2023-2027 LandscapeCombinator. All Rights Reserved.

#include "LCCommon/Expression.h"
#include "LCCommon/LogLCCommon.h"
#include "LCCommon/LCBlueprintLibrary.h"
#include "ConcurrencyHelpers/LCReporter.h"
#include "String/ParseTokens.h"

#define LOCTEXT_NAMESPACE "FLCCommonModule"

FString FExpression::ToString() const
{
	FString Str;

	switch (ExprType)
	{
	case EExprType::Leaf:
		Str = Symbol;
		break;

	case EExprType::Concat:
		Str = TEXT("[");
		for (int32 i = 0; i < Children.Num(); ++i)
		{
			if (!Children[i]) continue;
			Str += Children[i]->ToString();
			if (i < Children.Num() - 1) Str += TEXT(",");
		}
		Str += TEXT("]");
		break;

	case EExprType::Repeat:
		Str = RepeatedChild ? RepeatedChild->ToString() : "?";
		if (RepeatCount > 0)
			Str += FString::Printf(TEXT(" %d"), RepeatCount);
		else
			Str += (Repetition == ERepetitionType::ZeroOrMore) ? TEXT("*") :
					(Repetition == ERepetitionType::OneOrMore) ? TEXT("+") : TEXT("");
		break;

	case EExprType::RandomChoice:
		Str = TEXT("{");
		for (int32 i = 0; i < Choices.Num(); ++i)
		{
			if (!Choices[i].Child) continue;

			Str += Choices[i].Child->ToString() + FString::Printf(TEXT(":%.2f"), Choices[i].Weight);
			if (i < Choices.Num() - 1) Str += TEXT(",");
		}
		Str += TEXT("}");
		break;
	}

	return Str;
}

FExpression* FExpression::Clone() const
{
	FExpression *Copy = new FExpression(*this);

	Copy->Children.Reset();
	for (auto& Child : Children)
		if (Child) Copy->Children.Add(Child->Clone());

	Copy->Choices.Reset();
	for (auto& Choice : Choices)
		if (Choice.Child) Copy->Choices.Add({ Choice.Child->Clone(), Choice.Weight });

	Copy->RepeatedChild = RepeatedChild ? RepeatedChild->Clone() : nullptr;
	return Copy;
}

TArray<FString> FExpression::Lexer(const FString& Input)
{
	TArray<FString> Tokens;
	FString Current;
	for (TCHAR C : Input)
	{
		if (FChar::IsAlnum(C)) Current.AppendChar(C);
		else
		{
			if (!Current.IsEmpty()) { Tokens.Add(Current); Current.Empty(); }
			if (!FChar::IsWhitespace(C)) Tokens.Add(FString(1, &C));
		}
	}
	if (!Current.IsEmpty()) Tokens.Add(Current);

	return Tokens;
}

FExpression* FExpression::Parse(const TArray<FString>& Tokens, int32& Index)
{
	if (Index >= Tokens.Num())
		return nullptr;

	FString Token = Tokens[Index];
	FExpression* Expr = new FExpression();

	// Leaf
	if (!Token.StartsWith("{") && !Token.StartsWith("["))
	{
		Expr->ExprType = EExprType::Leaf;
		Expr->Symbol = Token;
		Index++;
	}
	// Concat [ ... ]
	else if (Token == "[")
	{
		Expr->ExprType = EExprType::Concat;
		Index++; // skip '['

		while (Index < Tokens.Num() && Tokens[Index] != "]")
		{
			if (Tokens[Index] == ",")
			{
				Index++;
				continue;
			}

			FExpression* Child = Parse(Tokens, Index);
			if (!Child)
			{
				delete Expr;
				return nullptr;
			}
			Expr->Children.Add(Child);
		}

		if (Index >= Tokens.Num() || Tokens[Index] != "]")
		{
			delete Expr;
			return nullptr;
		}
		Index++; // skip ']'
	}
	// RandomChoice { ... }
	else if (Token == "{")
	{
		Expr->ExprType = EExprType::RandomChoice;
		Index++; // skip '{'

		while (Index < Tokens.Num() && Tokens[Index] != "}")
		{
			if (Tokens[Index] == ",")
			{
				Index++;
				continue;
			}

			FExpression* Child = Parse(Tokens, Index);
			if (!Child)
			{
				delete Expr;
				return nullptr;
			}

			float Weight = 1.0f;
			if (Index < Tokens.Num() && Tokens[Index] == ":")
			{
				Index++; // skip ':'
				if (Index >= Tokens.Num())
				{
					delete Expr;
					return nullptr;
				}
				Weight = FCString::Atof(*Tokens[Index]);
				Index++;
			}

			Expr->Choices.Add({ Child, Weight });
		}

		if (Index >= Tokens.Num() || Tokens[Index] != "}")
		{
			delete Expr;
			return nullptr;
		}
		Index++; // skip '}'
	}

	// Repetition * / + / count
	if (Index < Tokens.Num())
	{
		FString RepToken = Tokens[Index];
		int32 Count = FCString::Atoi(*RepToken);

		if (RepToken == "*" || RepToken == "+" || Count > 0)
		{
			FExpression* RepeatExpr = new FExpression();
			RepeatExpr->ExprType = EExprType::Repeat;
			RepeatExpr->RepeatedChild = Expr;
			RepeatExpr->Repetition = (RepToken == "*") ? ERepetitionType::ZeroOrMore : ERepetitionType::OneOrMore;
			RepeatExpr->RepeatCount = Count;
			Index++;
			return RepeatExpr;
		}
	}

	return Expr;
}

FExpression* FExpression::Parse(const TArray<FString>& Tokens)
{
	if (Tokens.IsEmpty())
	{
		FExpression *Result = new FExpression();
		Result->ExprType = EExprType::Concat;
		return Result;
	}

	TArray<FString> TokensCopy = Tokens;
	if (TokensCopy[0] != "[" || TokensCopy.Last() != "]")
	{
		TokensCopy.Insert("[", 0);
		TokensCopy.Add("]");
	}

	int32 Index = 0;
	FExpression* ParsedExpression = Parse(TokensCopy, Index);
	if (Index == TokensCopy.Num()) return ParsedExpression;
	else
	{
		UE_LOG(LogLCCommon, Error, TEXT("Internal error while parsing expression"));
		delete ParsedExpression;
		return nullptr;
	}
}

FExpression* FExpression::Parse(const FString& Input)
{
	auto Tokens = Lexer(Input);
	return Parse(Tokens);
}

void FExpression::NormalizeLoops()
{
	if (RepeatedChild) RepeatedChild->NormalizeLoops();
	for (auto& Child : Children) if (Child) Child->NormalizeLoops();
	for (auto& Choice : Choices) if (Choice.Child) Choice.Child->NormalizeLoops();

	if (ExprType == EExprType::Repeat && RepeatedChild)
	{
		if (RepeatCount > 0) // Fixed-count repeat
		{
			for (int i = 0; i < RepeatCount; ++i)
				Children.Add(RepeatedChild->Clone());

			ExprType = EExprType::Concat;
			RepeatCount = 0;

			delete RepeatedChild;
			RepeatedChild = nullptr;
		}
		else if (Repetition == ERepetitionType::OneOrMore) // Convert OneOrMore -> Concat + ZeroOrMore
		{
			FExpression* First = RepeatedChild->Clone();
			FExpression* Rest = new FExpression();
			Rest->ExprType = EExprType::Repeat;
			Rest->RepeatedChild = RepeatedChild; // reuse original pointer
			Rest->Repetition = ERepetitionType::ZeroOrMore;
			Rest->RepeatCount = 0;

			ExprType = EExprType::Concat;
			Children.Empty();
			Children.Add(First);
			Children.Add(Rest);
			RepeatedChild = nullptr;
		}
	}
}

void FExpression::EnqueueTopLevelRepeats(TQueue<FExpression*>& Queue)
{
	if (ExprType == EExprType::Repeat)
	{
		Queue.Enqueue(this);
		return;
	}

	for (FExpression* Child: Children) if (Child) Child->EnqueueTopLevelRepeats(Queue);
}

namespace
{
	constexpr double InfCostThreshold = DBL_MAX * 0.5;
	constexpr double CostEpsilon = 1e-6;

	double AddSaturated(double A, double B)
	{
		return (A >= InfCostThreshold || B >= InfCostThreshold) ? DBL_MAX : (A + B);
	}

	double MulSaturated(int32 Count, double Val)
	{
		if (Count <= 0) return 0.0;
		if (Val >= InfCostThreshold / static_cast<double>(Count)) return DBL_MAX;
		return static_cast<double>(Count) * Val;
	}

	struct FConcatBounds
	{
		double FiniteMin = 0.0;
		double FiniteMax = 0.0;
		int32 InfMinCount = 0;
		int32 InfMaxCount = 0;

		static FConcatBounds Build(const TArray<FExpression*>& Children)
		{
			FConcatBounds B;
			for (const FExpression* Child : Children) B.Add(Child);
			return B;
		}

		void Add(const FExpression* Child)
		{
			if (!Child) return;
			if (Child->MinCost >= InfCostThreshold) InfMinCount++;
			else FiniteMin += Child->MinCost;
			if (Child->MaxCost >= InfCostThreshold) InfMaxCount++;
			else FiniteMax += Child->MaxCost;
		}

		void Remove(const FExpression* Child)
		{
			if (!Child) return;
			if (Child->MinCost >= InfCostThreshold) InfMinCount--;
			else FiniteMin -= Child->MinCost;
			if (Child->MaxCost >= InfCostThreshold) InfMaxCount--;
			else FiniteMax -= Child->MaxCost;
		}

		TPair<double, double> ChildBudget(const FExpression* Child, double BMin, double BMax) const
		{
			const bool bChildInfMin = Child->MinCost >= InfCostThreshold;
			const bool bChildInfMax = Child->MaxCost >= InfCostThreshold;
			const bool bOthersInfMin = (InfMinCount - (bChildInfMin ? 1 : 0)) > 0;
			const bool bOthersInfMax = (InfMaxCount - (bChildInfMax ? 1 : 0)) > 0;
			const double OthersMin = bOthersInfMin ? DBL_MAX : FMath::Max(0.0, FiniteMin - (bChildInfMin ? 0.0 : Child->MinCost));
			const double OthersMax = bOthersInfMax ? DBL_MAX : FMath::Max(0.0, FiniteMax - (bChildInfMax ? 0.0 : Child->MaxCost));
			const double ChildBMin = bOthersInfMax ? 0.0 : FMath::Max(0.0, BMin - OthersMax);
			const double ChildBMax = (BMax >= InfCostThreshold) ? DBL_MAX : (bOthersInfMin ? 0.0 : FMath::Max(0.0, BMax - OthersMin));
			return { ChildBMin, ChildBMax };
		}
	};

	double ComputeNonRepeatSlack(const FExpression* Expr)
	{
		if (!Expr || Expr->ExprType == EExprType::Repeat) return 0.0;
		if (Expr->ExprType == EExprType::Leaf)
		{
			if (Expr->MaxCost >= InfCostThreshold) return DBL_MAX;
			return FMath::Max(0.0, Expr->MaxCost - Expr->MinCost);
		}
		if (Expr->ExprType == EExprType::Concat)
		{
			double Slack = 0.0;
			for (const FExpression* Child : Expr->Children) Slack = AddSaturated(Slack, ComputeNonRepeatSlack(Child));
			return Slack;
		}
		return 0.0;
	}
}

void FExpression::ComputeCostBounds(TFunctionRef<TPair<double, double>(const FString&)> CostBoundsFn)
{
	switch (ExprType)
	{
	case EExprType::Leaf:
	{
		const TPair<double, double> Bounds = CostBoundsFn(Symbol);
		MinCost = Bounds.Key;
		MaxCost = FMath::Max(Bounds.Key, Bounds.Value);
		break;
	}
	case EExprType::Concat:
	{
		MinCost = 0.0;
		MaxCost = 0.0;
		for (FExpression* Child : Children)
		{
			if (!Child) continue;
			Child->ComputeCostBounds(CostBoundsFn);
			MinCost = AddSaturated(MinCost, Child->MinCost);
			MaxCost = AddSaturated(MaxCost, Child->MaxCost);
		}
		break;
	}
	case EExprType::Repeat:
	{
		if (!RepeatedChild)
		{
			MinCost = DBL_MAX;
			MaxCost = 0.0;
		}
		else
		{
			RepeatedChild->ComputeCostBounds(CostBoundsFn);
			if (RepeatCount > 0)
			{
				MinCost = MulSaturated(RepeatCount, RepeatedChild->MinCost);
				MaxCost = MulSaturated(RepeatCount, RepeatedChild->MaxCost);
			}
			else if (Repetition == ERepetitionType::ZeroOrMore)
			{
				MinCost = 0.0;
				MaxCost = RepeatedChild->MaxCost > 0.0 ? DBL_MAX : 0.0;
			}
			else
			{
				MinCost = RepeatedChild->MinCost;
				MaxCost = RepeatedChild->MaxCost > 0.0 ? DBL_MAX : RepeatedChild->MinCost;
			}
		}
		break;
	}
	case EExprType::RandomChoice:
	{
		MinCost = DBL_MAX;
		MaxCost = 0.0;
		bool bAny = false;
		for (FWeightedChild& Choice : Choices)
		{
			if (!Choice.Child) continue;
			Choice.Child->ComputeCostBounds(CostBoundsFn);
			MinCost = FMath::Min(MinCost, Choice.Child->MinCost);
			MaxCost = FMath::Max(MaxCost, Choice.Child->MaxCost);
			bAny = true;
		}
		if (!bAny) MinCost = 0.0;
		break;
	}
	}
}

void FExpression::ComputeMinCost(TFunction<double(const FString&)> CostFn)
{
	ComputeCostBounds([&CostFn](const FString& S) -> TPair<double, double>
	{
		const double C = CostFn(S);
		return { C, C };
	});
}

bool FExpression::CanMatch(double BMin, double BMax) const
{
	if (MinCost > BMax + CostEpsilon || MaxCost < BMin - CostEpsilon) return false;
	if (ExprType == EExprType::Repeat)
	{
		if (!RepeatedChild) return false;
		if (RepeatCount > 0)
		{
			return MulSaturated(RepeatCount, RepeatedChild->MinCost) <= BMax + CostEpsilon &&
				MulSaturated(RepeatCount, RepeatedChild->MaxCost) >= BMin - CostEpsilon;
		}
		if (Repetition == ERepetitionType::ZeroOrMore && BMin <= CostEpsilon) return true;
		if (RepeatedChild->MaxCost <= 0.0) return false;
		if (RepeatedChild->MaxCost >= InfCostThreshold) return RepeatedChild->MinCost <= BMax + CostEpsilon;
		const double KMin = FMath::Max(1.0, FMath::CeilToDouble((BMin - CostEpsilon) / RepeatedChild->MaxCost));
		return RepeatedChild->MinCost * KMin <= BMax + CostEpsilon;
	}
	if (ExprType == EExprType::RandomChoice)
	{
		for (const FWeightedChild& Choice : Choices)
		{
			if (Choice.Child && Choice.Child->CanMatch(BMin, BMax)) return true;
		}
		return Choices.IsEmpty();
	}
	if (ExprType == EExprType::Concat)
	{
		const FConcatBounds Bounds = FConcatBounds::Build(Children);
		for (const FExpression* Child : Children)
		{
			if (!Child) continue;
			const TPair<double, double> Budget = Bounds.ChildBudget(Child, BMin, BMax);
			if (!Child->CanMatch(Budget.Key, Budget.Value)) return false;
		}
	}
	return true;
}

void FExpression::MakeChoices(const FRandomStream* RandomStream)
{
	MakeChoices(0.0, DBL_MAX, RandomStream);
}

void FExpression::MakeChoices(double BMin, double BMax, const FRandomStream* RandomStream)
{
	if (ExprType == EExprType::Repeat) return;

	if (ExprType == EExprType::RandomChoice && !Choices.IsEmpty())
	{
		TArray<int32> Valid;
		for (int32 i = 0; i < Choices.Num(); i++)
		{
			if (Choices[i].Child && Choices[i].Child->CanMatch(BMin, BMax)) Valid.Add(i);
		}
		if (Valid.IsEmpty())
		{
			for (int32 i = 0; i < Choices.Num(); i++)
			{
				if (Choices[i].Child && Choices[i].Child->MinCost <= BMax + CostEpsilon) Valid.Add(i);
			}
		}
		if (Valid.IsEmpty())
		{
			double BestMin = DBL_MAX;
			for (const FWeightedChild& Choice : Choices)
			{
				if (Choice.Child) BestMin = FMath::Min(BestMin, Choice.Child->MinCost);
			}
			for (int32 i = 0; i < Choices.Num(); i++)
			{
				if (Choices[i].Child && Choices[i].Child->MinCost <= BestMin + CostEpsilon) Valid.Add(i);
			}
		}

		TArray<FWeightedChild> Filtered;
		Filtered.Reserve(Valid.Num());
		for (const int32 Idx : Valid) Filtered.Add(Choices[Idx]);
		const int32 PickedFiltered = ULCBlueprintLibrary::GetRandomIndex(Filtered, RandomStream);
		const int32 Index = Valid.IsValidIndex(PickedFiltered) ? Valid[PickedFiltered] : (Valid.IsEmpty() ? 0 : Valid[0]);
		FExpression* Chosen = Choices[Index].Child;

		if (Chosen) Chosen->MakeChoices(BMin, BMax, RandomStream);

		for (int32 i = 0; i < Choices.Num(); i++)
			if (i != Index) delete Choices[i].Child;

		Choices.Empty();

		if (Chosen)
		{
			ExprType      = Chosen->ExprType;
			Symbol        = MoveTemp(Chosen->Symbol);
			Children      = MoveTemp(Chosen->Children);
			RepeatedChild = Chosen->RepeatedChild;
			Repetition    = Chosen->Repetition;
			RepeatCount   = Chosen->RepeatCount;
			MinCost       = Chosen->MinCost;
			MaxCost       = Chosen->MaxCost;

			Chosen->Children.Empty();
			Chosen->RepeatedChild = nullptr;
			delete Chosen;
		}
		return;
	}

	if (ExprType == EExprType::Concat)
	{
		FConcatBounds Bounds = FConcatBounds::Build(Children);
		for (int32 i = 0; i < Children.Num(); i++)
		{
			FExpression* Child = Children[i];
			if (!Child) continue;
			const TPair<double, double> Budget = Bounds.ChildBudget(Child, BMin, BMax);
			Bounds.Remove(Child);
			if (Child->ExprType == EExprType::RandomChoice && !Child->Choices.IsEmpty())
			{
				TArray<FWeightedChild> Compatible;
				for (const FWeightedChild& Choice : Child->Choices)
				{
					if (!Choice.Child || !Choice.Child->CanMatch(Budget.Key, Budget.Value)) continue;
					bool bSiblingsOk = true;
					Bounds.Add(Choice.Child);
					for (int32 j = 0; j < Children.Num(); j++)
					{
						if (j == i || !Children[j] || Children[j]->ExprType != EExprType::Repeat) continue;
						const TPair<double, double> SibBudget = Bounds.ChildBudget(Children[j], BMin, BMax);
						if (!Children[j]->CanMatch(SibBudget.Key, SibBudget.Value))
						{
							bSiblingsOk = false;
							break;
						}
					}
					Bounds.Remove(Choice.Child);
					if (bSiblingsOk) Compatible.Add(Choice);
				}
				if (!Compatible.IsEmpty() && Compatible.Num() < Child->Choices.Num())
				{
					TSet<const FExpression*> Kept;
					for (const FWeightedChild& C : Compatible) Kept.Add(C.Child);
					for (FWeightedChild& C : Child->Choices)
					{
						if (!Kept.Contains(C.Child)) delete C.Child;
					}
					Child->Choices = MoveTemp(Compatible);
				}
			}
			Child->MakeChoices(Budget.Key, Budget.Value, RandomStream);
			Bounds.Add(Child);
		}
		MinCost = Bounds.InfMinCount > 0 ? DBL_MAX : FMath::Max(0.0, Bounds.FiniteMin);
		MaxCost = Bounds.InfMaxCount > 0 ? DBL_MAX : FMath::Max(0.0, Bounds.FiniteMax);
	}
}

bool FExpression::Expand(double Size, FString &ExpressionStr, TFunction<double(const FString&)> CostFn, TArray<FString> &OutExpandedVars, const FRandomStream* RandomStream)
{
	return ExpandBounded(
		Size,
		ExpressionStr,
		[&CostFn](const FString& SymbolStr) -> TPair<double, double>
		{
			const double C = CostFn(SymbolStr);
			return { C, C };
		},
		OutExpandedVars,
		RandomStream
	);
}

bool FExpression::ExpandBounded(double Size, FString &ExpressionStr, TFunctionRef<TPair<double, double>(const FString&)> CostBoundsFn, TArray<FString> &OutExpandedVars, const FRandomStream* RandomStream)
{
	OutExpandedVars.Empty();

	FExpression *Root = Parse(ExpressionStr);
	if (!Root)
	{
		LCReporter::ShowError(FText::Format(
			LOCTEXT("InvalidExpression", "Could not parse expression: {0}.\nPlease check the logs for more details."),
			FText::FromString(ExpressionStr)
		));
		return false;
	}

	Root->NormalizeLoops();
	Root->ComputeCostBounds(CostBoundsFn);
	Root->MakeChoices(Size, Size, RandomStream);

	double RemainingSize = Size - Root->MinCost;

	if (RemainingSize >= -CostEpsilon)
	{
		double NonRepeatSlack = ComputeNonRepeatSlack(Root);
		TQueue<FExpression*> Queue;
		Root->EnqueueTopLevelRepeats(Queue);

		while (!Queue.IsEmpty())
		{
			FExpression* Current = nullptr;
			Queue.Dequeue(Current);

			if (!Current || Current->ExprType != EExprType::Repeat || !Current->RepeatedChild) continue;
			const double ChildMin = Current->RepeatedChild->MinCost;
			if (!FMath::IsFinite(ChildMin) || ChildMin <= CostEpsilon || ChildMin > RemainingSize + CostEpsilon) continue;

			const double CandBMax = FMath::Max(0.0, RemainingSize);
			const double CandBMin = (Queue.IsEmpty() && RemainingSize < 2.0 * ChildMin && NonRepeatSlack < InfCostThreshold)
				? FMath::Max(0.0, RemainingSize - NonRepeatSlack)
				: 0.0;
			FExpression* Candidate = Current->RepeatedChild->Clone();
			Candidate->MakeChoices(CandBMin, CandBMax, RandomStream);
			if (!FMath::IsFinite(Candidate->MinCost) || Candidate->MinCost <= CostEpsilon || Candidate->MinCost > RemainingSize + CostEpsilon)
			{
				delete Candidate;
				continue;
			}

			RemainingSize -= Candidate->MinCost;
			NonRepeatSlack = AddSaturated(NonRepeatSlack, ComputeNonRepeatSlack(Candidate));
			FExpression* Rest = new FExpression();
			Rest->ExprType = EExprType::Repeat;
			Rest->RepeatedChild = Current->RepeatedChild;
			Rest->Repetition = Current->Repetition;
			Rest->RepeatCount = Current->RepeatCount;
			Rest->MinCost = Current->MinCost;
			Rest->MaxCost = Current->MaxCost;

			Current->RepeatedChild = nullptr;
			Current->ExprType = EExprType::Concat;
			Current->Children.Empty();
			Current->Children.Add(Candidate);
			Current->Children.Add(Rest);
			Current->EnqueueTopLevelRepeats(Queue);
		}
	}

	Root->Flatten(OutExpandedVars);
	delete Root;

	return true;
}

void FExpression::Flatten(TArray<FString>& OutSymbols) const
{
	switch (ExprType)
	{
		case EExprType::Leaf:
			if (!Symbol.IsEmpty()) OutSymbols.Add(Symbol);
			break;

		case EExprType::Concat:
			for (const FExpression* Child : Children)
				if (Child) Child->Flatten(OutSymbols);
			break;

		default:
			break;
	}
}

TArray<FString> FExpression::Flatten() const
{
	TArray<FString> Result;
	Flatten(Result);
	return Result;
}

#undef LOCTEXT_NAMESPACE
