#include "McpRpc.h"

#include "Dom/JsonObject.h"
#include "Policies/CondensedJsonPrintPolicy.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"
#include "Serialization/JsonWriter.h"

#include "McpTools.h"

namespace
{
	FString JsonToString(const TSharedRef<FJsonObject>& Obj)
	{
		FString Out;
		auto Writer = TJsonWriterFactory<TCHAR, TCondensedJsonPrintPolicy<TCHAR>>::Create(&Out);
		FJsonSerializer::Serialize(Obj, Writer);
		return Out;
	}

	bool KeepEmptyCollection(const FString& Key)
	{
		static const TSet<FString> Collections{
			TEXT("items"), TEXT("inventory"), TEXT("nodes"), TEXT("storages"), TEXT("buildables"),
			TEXT("workbenches"), TEXT("workers"), TEXT("connections"), TEXT("powerSockets"), TEXT("remainingCosts"),
			TEXT("trees"), TEXT("inputs"), TEXT("outputs"), TEXT("refunded"), TEXT("overflow"), TEXT("gathered"),
			TEXT("schematics"), TEXT("recipes"), TEXT("results"), TEXT("ports"), TEXT("jobs"), TEXT("trains"),
			TEXT("production"), TEXT("circuits"), TEXT("generators"), TEXT("storageTotals"), TEXT("products"),
			TEXT("inputInventory"), TEXT("outputInventory"), TEXT("fuel"), TEXT("belts"), TEXT("wires"),
			TEXT("paidOffCost"), TEXT("remainingCost"), TEXT("task"), TEXT("entries"),
			TEXT("blueprints"), TEXT("pieces"), TEXT("pipes"), TEXT("uncaptured"), TEXT("copies"),
			TEXT("totalCost"), TEXT("missingUnlocks"), TEXT("reasons"), TEXT("charged"), TEXT("leftover"),
			TEXT("powerConsumers"), TEXT("byType"), TEXT("sockets"),
			TEXT("hardDrives"), TEXT("unclaimedHardDrives"), TEXT("previousSchematics"), TEXT("crashDebris"),
			TEXT("shopInventory")
		};
		return Collections.Contains(Key);
	}

	void CompactValue(const TSharedPtr<FJsonValue>& Value);

	void CompactObject(FJsonObject& Object)
	{
		for (auto It = Object.Values.CreateIterator(); It; ++It)
		{
			const FString& Key = It.Key();
			TSharedPtr<FJsonValue>& Value = It.Value();
			if (!Value || Value->Type == EJson::Null)
			{
				It.RemoveCurrent();
				continue;
			}
			CompactValue(Value);
			const bool bEmpty = (Value->Type == EJson::String && Value->AsString().IsEmpty())
				|| (Value->Type == EJson::Array && Value->AsArray().IsEmpty())
				|| (Value->Type == EJson::Object && Value->AsObject()->Values.IsEmpty());
			if (bEmpty && !KeepEmptyCollection(Key))
			{
				It.RemoveCurrent();
				continue;
			}
			const bool bCoordinate = Key == TEXT("x") || Key == TEXT("y") || Key == TEXT("z")
				|| Key == TEXT("cx") || Key == TEXT("cy") || Key == TEXT("cz")
				|| Key == TEXT("px") || Key == TEXT("py") || Key == TEXT("pz");
			if (Value->Type != EJson::Number) continue;
			const double Number = Value->AsNumber();
			if (!FMath::IsFinite(Number)) continue;
			if (bCoordinate)
			{
				const double Rounded = FMath::RoundToDouble(Number * 10.0) / 10.0;
				Value = MakeShared<FJsonValueNumberString>(FString::Printf(TEXT("%.1f"), Rounded));
			}
			else
			{
				const FString Original = Value->AsString();
				if (Original.Contains(TEXT(".")) && Original.Len() > 12)
				{
					FString Short = FString::Printf(TEXT("%.12g"), Number);
					if (Short.Len() < Original.Len()) Value = MakeShared<FJsonValueNumberString>(MoveTemp(Short));
				}
			}
		}
	}

	void CompactValue(const TSharedPtr<FJsonValue>& Value)
	{
		if (!Value) return;
		if (Value->Type == EJson::Object) CompactObject(*Value->AsObject());
		else if (Value->Type == EJson::Array)
		{
			for (const auto& Item : Value->AsArray()) CompactValue(Item);
		}
	}

	FString CompactToolText(const FString& Text)
	{
		TSharedPtr<FJsonObject> Parsed;
		if (!FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(Text), Parsed,
				FJsonSerializer::EFlags::StoreNumbersAsStrings) || !Parsed) return Text;
		CompactObject(*Parsed);
		return JsonToString(Parsed.ToSharedRef());
	}

	TSharedRef<FJsonObject> RpcMakeError(const TSharedPtr<FJsonValue>& Id, int32 Code, const FString& Message)
	{
		TSharedRef<FJsonObject> Resp = MakeShared<FJsonObject>();
		Resp->SetStringField(TEXT("jsonrpc"), TEXT("2.0"));
		TSharedRef<FJsonObject> Err = MakeShared<FJsonObject>();
		Err->SetNumberField(TEXT("code"), Code);
		Err->SetStringField(TEXT("message"), Message);
		Resp->SetObjectField(TEXT("error"), Err);
		Resp->SetField(TEXT("id"), Id.IsValid() ? Id : MakeShared<FJsonValueNull>());
		return Resp;
	}

	TSharedRef<FJsonObject> RpcMakeResult(const TSharedPtr<FJsonValue>& Id, TSharedPtr<FJsonValue> Result)
	{
		TSharedRef<FJsonObject> Resp = MakeShared<FJsonObject>();
		Resp->SetStringField(TEXT("jsonrpc"), TEXT("2.0"));
		Resp->SetField(TEXT("result"), Result.IsValid() ? Result : MakeShared<FJsonValueNull>());
		Resp->SetField(TEXT("id"), Id.IsValid() ? Id : MakeShared<FJsonValueNull>());
		return Resp;
	}
}

FString FMcpRpc::HandleRequest(const FString& RequestBody)
{
	TSharedPtr<FJsonObject> Req;
	const TSharedRef<TJsonReader<>> Reader = TJsonReaderFactory<>::Create(RequestBody);
	if (!FJsonSerializer::Deserialize(Reader, Req) || !Req.IsValid())
	{
		return JsonToString(RpcMakeError(nullptr, -32700, TEXT("parse error")));
	}

	const FString Method = Req->GetStringField(TEXT("method"));
	TSharedPtr<FJsonValue> Id = Req->TryGetField(TEXT("id"));

	if (Method == TEXT("initialize"))
	{
		TSharedRef<FJsonObject> Result = MakeShared<FJsonObject>();
		Result->SetStringField(TEXT("protocolVersion"), TEXT("2025-03-26"));
		TSharedRef<FJsonObject> Caps = MakeShared<FJsonObject>();
		Caps->SetObjectField(TEXT("tools"), MakeShared<FJsonObject>());
		Result->SetObjectField(TEXT("capabilities"), Caps);
		TSharedRef<FJsonObject> Info = MakeShared<FJsonObject>();
		Info->SetStringField(TEXT("name"), TEXT("satisfactory-mcp"));
		Info->SetStringField(TEXT("version"), TEXT("0.1.0"));
		Result->SetObjectField(TEXT("serverInfo"), Info);
		return JsonToString(RpcMakeResult(Id, MakeShared<FJsonValueObject>(Result)));
	}

	if (Method == TEXT("notifications/initialized") || Method == TEXT("initialized"))
	{
		return FString(); // notification: empty body
	}

	if (Method == TEXT("ping"))
	{
		return JsonToString(RpcMakeResult(Id, MakeShared<FJsonValueObject>(MakeShared<FJsonObject>())));
	}

	if (Method == TEXT("tools/list"))
	{
		TSharedPtr<FJsonValue> Tools;
		const TSharedRef<TJsonReader<>> TR = TJsonReaderFactory<>::Create(FMcpTools::GetToolsListJson());
		FJsonSerializer::Deserialize(TR, Tools);
		TSharedRef<FJsonObject> Result = MakeShared<FJsonObject>();
		if (Tools && Tools->Type == EJson::Array)
		{
			for (const auto& Tool : Tools->AsArray())
			{
				auto Properties = Tool->AsObject()->GetObjectField(TEXT("inputSchema"))->GetObjectField(TEXT("properties"));
				auto Verbose = MakeShared<FJsonObject>();
				Verbose->SetStringField(TEXT("type"), TEXT("boolean"));
				Verbose->SetBoolField(TEXT("default"), false);
				Verbose->SetStringField(TEXT("description"), TEXT("Preserve full fields and coordinate precision in the reply."));
				Properties->SetObjectField(TEXT("verbose"), Verbose);
			}
		}
		Result->SetField(TEXT("tools"), Tools.IsValid() ? Tools : MakeShared<FJsonValueArray>(TArray<TSharedPtr<FJsonValue>>()));
		return JsonToString(RpcMakeResult(Id, MakeShared<FJsonValueObject>(Result)));
	}

	if (Method == TEXT("tools/call"))
	{
		const TSharedPtr<FJsonObject>* ParamsObj = nullptr;
		if (!Req->TryGetObjectField(TEXT("params"), ParamsObj) || !ParamsObj)
		{
			return JsonToString(RpcMakeError(Id, -32602, TEXT("invalid params")));
		}
		const FString ToolName = (*ParamsObj)->GetStringField(TEXT("name"));
		FString ArgsJson;
		bool bVerbose = false;
		const TSharedPtr<FJsonObject>* ArgsObj = nullptr;
		if ((*ParamsObj)->TryGetObjectField(TEXT("arguments"), ArgsObj) && ArgsObj)
		{
			(*ArgsObj)->TryGetBoolField(TEXT("verbose"), bVerbose);
			ArgsJson = JsonToString(ArgsObj->ToSharedRef());
		}

		const FMcpToolResult ToolResult = FMcpTools::Call(ToolName, ArgsJson);

		TSharedRef<FJsonObject> Result = MakeShared<FJsonObject>();
		TArray<TSharedPtr<FJsonValue>> Content;
		TSharedRef<FJsonObject> TextItem = MakeShared<FJsonObject>();
		TextItem->SetStringField(TEXT("type"), TEXT("text"));
		TextItem->SetStringField(TEXT("text"), bVerbose ? ToolResult.Text : CompactToolText(ToolResult.Text));
		Content.Add(MakeShared<FJsonValueObject>(TextItem));
		if (!ToolResult.ImageBase64.IsEmpty())
		{
			TSharedRef<FJsonObject> ImageItem = MakeShared<FJsonObject>();
			ImageItem->SetStringField(TEXT("type"), TEXT("image"));
			ImageItem->SetStringField(TEXT("data"), ToolResult.ImageBase64);
			ImageItem->SetStringField(TEXT("mimeType"), ToolResult.ImageMimeType);
			Content.Add(MakeShared<FJsonValueObject>(ImageItem));
		}
		Result->SetArrayField(TEXT("content"), Content);
		Result->SetBoolField(TEXT("isError"), ToolResult.bIsError);
		return JsonToString(RpcMakeResult(Id, MakeShared<FJsonValueObject>(Result)));
	}

	return JsonToString(RpcMakeError(Id, -32601, FString::Printf(TEXT("method not found: %s"), *Method)));
}
