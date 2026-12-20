#include "McpWorker.h"
#include "McpToolsInternal.h"

#include "Engine/World.h"

namespace McpWorkerQueue
{
	constexpr int32 MaxJobs = 128;

	FMcpToolResult Error(const FString& Text)
	{
		const auto Result = MakeShared<FJsonObject>();
		Result->SetStringField(TEXT("error"), Text);
		return {true, McpInternal::FinishJson(Result)};
	}

	bool Validate(const TSharedPtr<FJsonObject>& Job, FString& Reason)
	{
		if (!Job || !Job->HasTypedField<EJson::String>(TEXT("type")))
		{
			Reason = TEXT("each job requires a type");
			return false;
		}
		const FString Type = Job->GetStringField(TEXT("type"));
		if (Type == TEXT("wait"))
		{
			double Seconds = 0.0;
			if (Job->TryGetNumberField(TEXT("seconds"), Seconds) && FMath::IsFinite(Seconds)
				&& Seconds >= 0.0 && Seconds <= 86400.0) return true;
			Reason = TEXT("wait requires seconds from 0 to 86400");
			return false;
		}
		if (Type == TEXT("deposit") || Type == TEXT("withdraw"))
		{
			const TSharedPtr<FJsonObject>* Endpoint = nullptr;
			FString Item, CountMode;
			int32 Count = 0;
			if (Job->TryGetObjectField(TEXT("endpoint"), Endpoint)
				&& Job->TryGetStringField(TEXT("item"), Item) && !Item.IsEmpty()
				&& ((Job->HasTypedField<EJson::Number>(TEXT("count")) && Job->TryGetNumberField(TEXT("count"), Count)
					&& Count > 0 && Count <= 10000)
					|| (Job->HasTypedField<EJson::String>(TEXT("count"))
						&& Job->TryGetStringField(TEXT("count"), CountMode) && CountMode == TEXT("all")))) return true;
			Reason = TEXT("deposit and withdraw require endpoint, item and a positive count or all");
			return false;
		}
		if (Type == TEXT("refuel") || Type == TEXT("gather")) return true;
		if (Type == TEXT("move") || Type == TEXT("mine") || Type == TEXT("craft"))
		{
			double X = 0, Y = 0, Z = 0;
			if (!Job->TryGetNumberField(TEXT("x"), X) || !Job->TryGetNumberField(TEXT("y"), Y)
				|| !Job->TryGetNumberField(TEXT("z"), Z) || FVector(X, Y, Z).ContainsNaN())
			{
				Reason = Type + TEXT(" requires numeric x,y,z");
				return false;
			}
			if (Type == TEXT("mine"))
			{
				const TSharedPtr<FJsonObject>* Until = nullptr;
				if (!Job->TryGetObjectField(TEXT("until"), Until))
				{
					Reason = TEXT("mine requires an until object containing count or inventory");
					return false;
				}
			}
			if (Type == TEXT("craft"))
			{
				FString Recipe;
				int32 Count = 0;
				if (!Job->TryGetStringField(TEXT("recipe"), Recipe) || Recipe.IsEmpty()
					|| !Job->TryGetNumberField(TEXT("count"), Count) || Count < 1 || Count > 1000)
				{
					Reason = TEXT("craft requires recipe and count from 1 to 1000");
					return false;
				}
			}
			return true;
		}
		Reason = TEXT("unknown worker job type: ") + Type;
		return false;
	}

	TSharedPtr<FJsonObject> Run(const FString& Tool, const TSharedRef<FJsonObject>& Args)
	{
		const auto Result = FMcpTools::Call(Tool, McpInternal::FinishJson(Args), true);
		auto Reply = McpInternal::ParseArgs(Result.Text);
		if (Result.bIsError && !Reply->HasField(TEXT("error"))) Reply->SetStringField(TEXT("error"), Result.Text);
		return Reply;
	}

	TSharedRef<FJsonObject> WorkerAction(const FString& Name, const TCHAR* Action)
	{
		auto Args = MakeShared<FJsonObject>();
		Args->SetStringField(TEXT("worker"), Name);
		Args->SetStringField(TEXT("action"), Action);
		return Args;
	}
}

bool AMcpWorker::UpdateQueue(TArray<FString> Jobs, bool bReplace, TOptional<int32> Passes, FString& Error)
{
	const int32 Existing = bReplace ? 0 : QueuedJobs.Num();
	if (Existing + Jobs.Num() > McpWorkerQueue::MaxJobs)
	{
		Error = TEXT("queue holds at most 128 jobs");
		return false;
	}
	if (bReplace)
	{
		if (!QueueTool.IsEmpty()) McpWorkerQueue::Run(QueueTool, McpWorkerQueue::WorkerAction(WorkerName, TEXT("cancel")));
		if (QueueDeadline >= 0.0) SetTask({});
		QueuedJobs.Reset();
		QueueIndex = QueueProgress = 0;
		QueueWaitLeft = QueueDeadline = QueueStalledSince = -1.0;
		QueuePasses = 1;
		QueueTool.Reset();
	}
	QueuedJobs.Append(MoveTemp(Jobs));
	if (Passes.IsSet()) QueuePasses = Passes.GetValue();
	QueueError.Reset();
	return true;
}

void AMcpWorker::FinishQueuedJob()
{
	QueueTool.Reset();
	QueueProgress = 0;
	QueueWaitLeft = QueueDeadline = QueueStalledSince = -1.0;
	if (++QueueIndex < QueuedJobs.Num()) return;
	if (QueuePasses > 1 || QueuePasses == -1)
	{
		if (QueuePasses > 1) --QueuePasses;
		QueueIndex = 0;
		return;
	}
	QueuedJobs.Reset();
	QueueIndex = 0;
}

void AMcpWorker::PauseQueue(const FString& Error)
{
	QueueError = Error;
	QueueStalledSince = -1.0;
	QueueTool.Reset();
}

void AMcpWorker::SaveQueueProgress()
{
	if (QueueDeadline >= 0.0) QueueWaitLeft = FMath::Max(0.0, QueueDeadline - GetWorld()->GetTimeSeconds());
	if (QueueTool.IsEmpty() || !QueuedJobs.IsValidIndex(QueueIndex)) return;
	const auto Progress = McpWorkerQueue::Run(QueueTool, McpWorkerQueue::WorkerAction(WorkerName, TEXT("status")));
	const FString Field = QueueTool == TEXT("hand_craft") ? TEXT("completedCycles") : TEXT("itemsCollected");
	int32 Done = 0;
	if (Progress->TryGetNumberField(Field, Done)) QueueProgress = QueueStartProgress + Done;
	FString State;
	Progress->TryGetStringField(TEXT("state"), State);
	if (State == TEXT("completed") || State == TEXT("arrived")) FinishQueuedJob();
	else if (State != TEXT("running") && State != TEXT("waiting"))
	{
		FString Error;
		if (!Progress->TryGetStringField(TEXT("error"), Error)) Progress->TryGetStringField(TEXT("reason"), Error);
		PauseQueue(QueueTool + TEXT(": ") + (Error.IsEmpty() ? State : Error));
	}
}

TSharedRef<FJsonObject> AMcpWorker::DescribeQueueOnly() const
{
	auto Reply = MakeShared<FJsonObject>();
	Reply->SetStringField(TEXT("worker"), WorkerName);
	DescribeQueue(*Reply);
	return Reply;
}

void AMcpWorker::DescribeQueue(FJsonObject& Reply) const
{
	Reply.SetNumberField(TEXT("queueLength"), QueuedJobs.Num() - QueueIndex);
	Reply.SetBoolField(TEXT("queuePaused"), !QueueError.IsEmpty());
	Reply.SetStringField(TEXT("lastError"), QueueError);
	if (!QueuedJobs.IsValidIndex(QueueIndex)) return;
	const auto Job = McpInternal::ParseArgs(QueuedJobs[QueueIndex]);
	Reply.SetStringField(TEXT("currentJob"), Job->GetStringField(TEXT("type")));
	Reply.SetNumberField(TEXT("queueRepeat"), QueuePasses);
}

void AMcpWorker::TickQueue()
{
	if (!QueueError.IsEmpty() || !QueuedJobs.IsValidIndex(QueueIndex)) return;
	const double Now = GetWorld()->GetTimeSeconds();
	if (Now < NextQueueUpdate) return;
	NextQueueUpdate = Now + 0.10;
	const auto Job = McpInternal::ParseArgs(QueuedJobs[QueueIndex]);
	const FString Type = Job->GetStringField(TEXT("type"));
	if (!QueueTool.IsEmpty())
	{
		const auto Progress = McpWorkerQueue::Run(QueueTool, McpWorkerQueue::WorkerAction(WorkerName, TEXT("status")));
		int32 Done = 0;
		if (Progress->TryGetNumberField(QueueTool == TEXT("hand_craft") ? TEXT("completedCycles") : TEXT("itemsCollected"), Done))
			QueueProgress = QueueStartProgress + Done;
		FString State, Error;
		Progress->TryGetStringField(TEXT("state"), State);
		if (State == TEXT("running"))
		{
			QueueStalledSince = -1.0;
			return;
		}
		if (State == TEXT("waiting"))
		{
			if (QueueStalledSince < 0.0) QueueStalledSince = Now;
			if (Now - QueueStalledSince < 5.0) return;
			Progress->TryGetStringField(TEXT("reason"), Error);
			McpWorkerQueue::Run(QueueTool, McpWorkerQueue::WorkerAction(WorkerName, TEXT("cancel")));
			PauseQueue(Type + TEXT(": ") + Error);
			return;
		}
		if (State == TEXT("completed") || State == TEXT("arrived")) FinishQueuedJob();
		else
		{
			if (!Progress->TryGetStringField(TEXT("error"), Error)) Progress->TryGetStringField(TEXT("reason"), Error);
			PauseQueue(Type + TEXT(": ") + (Error.IsEmpty() ? State : Error));
		}
		return;
	}
	if (Type == TEXT("wait"))
	{
		if (QueueDeadline < 0.0)
		{
			if (IsBusy()) return;
			const double Seconds = QueueWaitLeft < 0.0 ? Job->GetNumberField(TEXT("seconds")) : QueueWaitLeft;
			QueueDeadline = Now + Seconds;
			SetTask(TEXT("Waiting"));
		}
		if (Now >= QueueDeadline)
		{
			SetTask({});
			FinishQueuedJob();
		}
		return;
	}
	if (IsBusy() || (Type != TEXT("move") && !IsAreaReady())) return;

	Job->SetStringField(TEXT("worker"), WorkerName);
	Job->SetStringField(TEXT("action"), TEXT("start"));
	FString Tool;
	if (Type == TEXT("move")) Tool = TEXT("worker_move");
	else if (Type == TEXT("mine"))
	{
		Tool = TEXT("hand_mine");
		const TSharedPtr<FJsonObject>* Until = nullptr;
		int32 Requested = 0;
		if (Job->TryGetObjectField(TEXT("until"), Until) && (*Until)->TryGetNumberField(TEXT("count"), Requested))
		{
			if (QueueProgress >= Requested)
			{
				FinishQueuedJob();
				return;
			}
			(*Until)->SetNumberField(TEXT("count"), Requested - QueueProgress);
		}

	}
	else if (Type == TEXT("craft"))
	{
		Tool = TEXT("hand_craft");
		const int32 Remaining = static_cast<int32>(Job->GetNumberField(TEXT("count"))) - QueueProgress;
		if (Remaining <= 0)
		{
			FinishQueuedJob();
			return;
		}
		Job->SetNumberField(TEXT("cycles"), Remaining);
	}
	else if (Type == TEXT("gather")) Tool = TEXT("gather_area");
	else if (Type == TEXT("refuel"))
	{
		const auto Result = ToolRefuelGenerators(Job, this);
		const auto Reply = McpInternal::ParseArgs(Result.Text);
		int32 Matched = 0, Unfilled = 0;
		Reply->TryGetNumberField(TEXT("matched"), Matched);
		Reply->TryGetNumberField(TEXT("unfilled"), Unfilled);
		if (!Result.bIsError && Matched > 0 && Unfilled == 0) FinishQueuedJob();
		else
		{
			FString Why;
			if (!Reply->TryGetStringField(TEXT("error"), Why))
			{
				if (Matched == 0) Why = TEXT("no generators in the requested area");
				else
				{
					for (const auto& Value : Reply->GetArrayField(TEXT("generators")))
					{
						if (Value->AsObject()->TryGetStringField(TEXT("reason"), Why)) break;
					}
					if (Why.IsEmpty()) Why = TEXT("target fuel level was not reached");
				}
			}
			PauseQueue(TEXT("refuel: ") + Why);
		}
		return;
	}
	else
	{
		auto Endpoint = Job->GetObjectField(TEXT("endpoint"));
		auto Worker = MakeShared<FJsonObject>();
		Worker->SetStringField(TEXT("slot"), TEXT("worker"));
		Worker->SetStringField(TEXT("worker"), WorkerName);
		auto Transfer = MakeShared<FJsonObject>();
		Transfer->SetObjectField(TEXT("from"), Type == TEXT("deposit") ? Worker : Endpoint);
		Transfer->SetObjectField(TEXT("to"), Type == TEXT("deposit") ? Endpoint : Worker);
		Transfer->SetStringField(TEXT("item"), Job->GetStringField(TEXT("item")));
		int32 Requested = 0;
		const bool bAll = Job->HasTypedField<EJson::String>(TEXT("count"));
		if (!bAll) Job->TryGetNumberField(TEXT("count"), Requested);
		const int32 Remaining = bAll ? 10000 : Requested - QueueProgress;
		if (Remaining <= 0)
		{
			FinishQueuedJob();
			return;
		}
		Transfer->SetNumberField(TEXT("count"), Remaining);
		const auto TransferResult = ToolTransferItems(Transfer, this);
		const auto Reply = McpInternal::ParseArgs(TransferResult.Text);
		int32 Moved = 0, SourceCount = 0;
		if (!Reply->TryGetNumberField(TEXT("moved"), Moved) || !Reply->TryGetNumberField(TEXT("sourceCount"), SourceCount))
		{
			PauseQueue(Type + TEXT(": ") + Reply->GetStringField(TEXT("error")));
			return;
		}
		QueueProgress += Moved;
		if ((bAll && SourceCount == 0) || (!bAll && QueueProgress >= Requested)) FinishQueuedJob();
		else if (Moved < Remaining) PauseQueue(Type + TEXT(": source or destination could not transfer the full amount"));
		return;
	}
	const auto Reply = McpWorkerQueue::Run(Tool, Job.ToSharedRef());
	FString State, Error;
	if (Reply->TryGetStringField(TEXT("error"), Error))
	{
		PauseQueue(Type + TEXT(": ") + Error);
		return;
	}
	Reply->TryGetStringField(TEXT("state"), State);
	if (State == TEXT("running") || State == TEXT("waiting"))
	{
		QueueTool = Tool;
		QueueStartProgress = QueueProgress;
	}
	else if (State == TEXT("completed") || State == TEXT("arrived")) FinishQueuedJob();
	else
	{
		Reply->TryGetStringField(TEXT("reason"), Error);
		PauseQueue(Type + TEXT(": ") + (Error.IsEmpty() ? State : Error));
	}
}

FMcpToolResult ToolWorkerQueue(const TSharedPtr<FJsonObject>& Args)
{
	FString Name, Mode = TEXT("append");
	const TArray<TSharedPtr<FJsonValue>>* Jobs = nullptr;
	if (!McpInternal::ReadWorkerName(Args, Name) || Name.IsEmpty()
		|| !Args->TryGetArrayField(TEXT("jobs"), Jobs) || Jobs->Num() > McpWorkerQueue::MaxJobs
		|| (Args->HasField(TEXT("mode")) && !Args->TryGetStringField(TEXT("mode"), Mode))
		|| (Mode != TEXT("append") && Mode != TEXT("replace"))) return McpWorkerQueue::Error(TEXT("worker, jobs array and mode append or replace required"));

	TOptional<int32> Passes;
	if (Args->HasField(TEXT("repeat")))
	{
		FString Repeat;
		int32 Count = 0;
		if (Args->TryGetStringField(TEXT("repeat"), Repeat) && Repeat == TEXT("forever")) Passes = -1;
		else if (Args->TryGetNumberField(TEXT("repeat"), Count) && Count > 0 && Count <= 10000) Passes = Count;
		else return McpWorkerQueue::Error(TEXT("repeat must be a number of passes from 1 to 10000 or forever"));
	}
	TArray<FString> Serialized;
	int32 Index = 0;
	for (const auto& Value : *Jobs)
	{
		const TSharedPtr<FJsonObject> Job = Value && Value->Type == EJson::Object ? Value->AsObject() : nullptr;
		FString Reason;
		if (!McpWorkerQueue::Validate(Job, Reason)) return McpWorkerQueue::Error(FString::Printf(TEXT("job %d: %s"), Index, *Reason));
		Serialized.Add(McpInternal::FinishJson(Job.ToSharedRef()));
		++Index;
	}

	FMcpToolResult Result = McpWorkerQueue::Error(TEXT("worker unavailable"));
	McpInternal::RunOnGameThread([&]()
	{
		AMcpWorker* Worker = McpInternal::FindWorker(McpInternal::GetGameWorld(), Name);
		if (!Worker) return;
		FString Reason;
		if (!Worker->UpdateQueue(MoveTemp(Serialized), Mode == TEXT("replace"), Passes, Reason))
		{
			Result = McpWorkerQueue::Error(Reason);
			return;
		}
		Result = {false, McpInternal::FinishJson(Worker->DescribeQueueOnly())};
	});
	return Result;
}
