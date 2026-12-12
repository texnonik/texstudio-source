// From Teero888/ddnet_editor_mcp (zlib license, see license.txt), the editor MCP server, used in TexStudio.
#include "mcp.h"

#include "automation.h"
#include "editor.h"
#include "mapitems/image.h"
#include "mapitems/sound.h"
#include "mcp_protocol.h"
#include "mcp_server.h"

#include <base/fs.h>
#include <base/io.h>
#include <base/mem.h>
#include <base/str.h>
#include <base/time.h>

#include <engine/gfx/image_loader.h>
#include <engine/console.h>
#include <engine/gfx/image_manipulation.h>
#include <engine/shared/config.h>
#include <engine/storage.h>

IConsole *CEditor::Console()
{
	return Kernel()->RequestInterface<IConsole>();
}

#include <algorithm>
#include <climits>
#include <cmath>

namespace
{
	using namespace EditorMcp;
	using PJson = std::unique_ptr<json_value, decltype(&json_value_free)>;
	PJson Parse(const std::string &Text)
	{
		return PJson(JsonParse(Text.c_str(), Text.size()), json_value_free);
	}
	const char *String(const json_value *pValue)
	{
		return pValue->type == json_string ? pValue->u.string.ptr : "";
	}
	std::string ToolError(const std::string &Message, const std::vector<std::string> &Results = {})
	{
		std::string Completed = "[";
		for(size_t i = 0; i < Results.size(); ++i)
			Completed += (i ? "," : "") + Results[i];
		return "{\"isError\":true,\"content\":[{\"type\":\"text\",\"text\":" + Quote("{\"error\":" + Quote(Message) + ",\"completed_results\":" + Completed + "]}") + "}]}";
	}
	std::string Base64(const void *pData, size_t Size)
	{
		std::string Result((Size + 2) / 3 * 4 + 1, '\0');
		str_base64(Result.data(), Result.size(), pData, Size);
		Result.pop_back();
		return Result;
	}
	std::string MediaResult(const std::string &Data, const char *pType, const char *pMime, const std::string &Metadata)
	{
		return "{\"content\":[{\"type\":\"text\",\"text\":" + Quote(Metadata) + "},{\"type\":" + Quote(pType) + ",\"mimeType\":" + Quote(pMime) + ",\"data\":" + Quote(Data) + "}],\"structuredContent\":" + Metadata + "}";
	}
	std::string ImageResult(CImageInfo &Image, int MaxSize, const std::string &Extra = "")
	{
		const size_t OriginalWidth = Image.m_Width, OriginalHeight = Image.m_Height;
		if(std::max(Image.m_Width, Image.m_Height) > (size_t)MaxSize)
		{
			const double Scale = MaxSize / (double)std::max(Image.m_Width, Image.m_Height);
			ResizeImage(Image, std::max(1, (int)std::round(Image.m_Width * Scale)), std::max(1, (int)std::round(Image.m_Height * Scale)));
		}
		CByteBufferWriter Writer;
		if(!CImageLoader::SavePng(Writer, Image))
			return ToolError("PNG encoding failed");
		const std::string Metadata = "{\"original_size\":[" + std::to_string(OriginalWidth) + "," + std::to_string(OriginalHeight) + "],\"image_size\":[" + std::to_string(Image.m_Width) + "," + std::to_string(Image.m_Height) + "]" + Extra + "}";
		return MediaResult(Base64(Writer.Data(), Writer.Size()), "image", "image/png", Metadata);
	}
	std::string TemporaryName(const char *pExtension)
	{
		static unsigned Sequence = 0;
		return "mcp-" + std::to_string(time_get()) + "-" + std::to_string(++Sequence) + pExtension;
	}
	bool Run(CEditor *pEditor, const std::string &Commands, std::vector<std::string> &Results, std::string &Error)
	{
		auto Json = Parse(Commands);
		if(!Json)
		{
			Error = "Invalid operation JSON";
			return false;
		}
		return RunEditorOperations(pEditor, *Json, Results, Error);
	}
	struct CJob
	{
		std::string m_Id;
		std::string m_Path;
		std::string m_Resolved;
		std::string m_Result;
		bool m_Save = false;
		bool m_IncludeUi = false;
		int m_MaxSize = 1200;
		int m_X = 0, m_Y = 0, m_Width = 0, m_Height = 0;
		int64_t m_Deadline = time_get() + 10 * time_freq();
		~CJob()
		{
			if(!m_Save && !m_Resolved.empty())
				(void)fs_remove(m_Resolved.c_str());
		}
	};
	bool FinishJob(CEditor *pEditor, CEditorMcpServer::CRequest &Request)
	{
		auto pJob = std::static_pointer_cast<CJob>(Request.m_pUserState);
		if(pJob->m_Save)
		{
			if(pEditor->IsSaving(pJob->m_Path.c_str()))
				return false;
			const auto It = pEditor->m_AutomationSaveResults.find(pJob->m_Path);
			if(It == pEditor->m_AutomationSaveResults.end())
				Request.m_Response = Rpc(pJob->m_Id, ToolError("Save completion status expired"));
			else if(!It->second.empty())
				Request.m_Response = Rpc(pJob->m_Id, ToolError(It->second));
			else
			{
				IOHANDLE File = io_open(pJob->m_Resolved.c_str(), IOFLAG_READ);
				if(!File)
					Request.m_Response = Rpc(pJob->m_Id, ToolError("Saved file is missing"));
				else
				{
					const long Size = io_length(File);
					io_close(File);
					Request.m_Response = Rpc(pJob->m_Id, TextResult("{\"path\":" + Quote(pJob->m_Resolved) + ",\"bytes\":" + std::to_string(Size) + "}"));
				}
			}
			return true;
		}
		IOHANDLE File = io_open(pJob->m_Resolved.c_str(), IOFLAG_READ);
		if(!File)
		{
			if(time_get() > pJob->m_Deadline)
			{
				Request.m_Response = Rpc(pJob->m_Id, ToolError("Screenshot capture did not finish within 10 seconds; check the editor log"));
				return true;
			}
			return false;
		}
		// The screenshot worker closes its file only after writing the IEND chunk.
		const long Size = io_length(File);
		unsigned char aEnd[12]{};
		if(Size >= 12)
		{
			io_seek(File, Size - 12, EIoSeekOrigin::START);
			io_read(File, aEnd, sizeof(aEnd));
		}
		if(Size < 12 || mem_comp(aEnd, "\0\0\0\0IEND\xae\x42\x60\x82", 12))
		{
			io_close(File);
			if(time_get() > pJob->m_Deadline)
			{
				Request.m_Response = Rpc(pJob->m_Id, ToolError("Screenshot file was not completed within 10 seconds; check the editor log"));
				return true;
			}
			return false;
		}
		io_seek(File, 0, EIoSeekOrigin::START);
		CImageInfo Image;
		int Incompatible;
		if(!CImageLoader::LoadPng(File, pJob->m_Resolved.c_str(), Image, Incompatible))
		{
			Request.m_Response = Rpc(pJob->m_Id, ToolError("Could not read screenshot"));
			return true;
		}
		ConvertToRgba(Image);
		if(!pJob->m_IncludeUi)
		{
			if(pJob->m_X < 0 || pJob->m_Y < 0 || pJob->m_Width <= 0 || pJob->m_Height <= 0 || (size_t)(pJob->m_X + pJob->m_Width) > Image.m_Width || (size_t)(pJob->m_Y + pJob->m_Height) > Image.m_Height)
			{
				Request.m_Response = Rpc(pJob->m_Id, ToolError("Viewport changed during capture; request another preview"));
				return true;
			}
			CImageInfo Crop;
			Crop.m_Width = pJob->m_Width;
			Crop.m_Height = pJob->m_Height;
			Crop.m_Format = CImageInfo::FORMAT_RGBA;
			Crop.Allocate();
			Crop.CopyRectFrom(Image, pJob->m_X, pJob->m_Y, Crop.m_Width, Crop.m_Height, 0, 0);
			Image = std::move(Crop);
		}
		Request.m_Response = Rpc(pJob->m_Id, ImageResult(Image, pJob->m_MaxSize, ",\"camera\":" + pJob->m_Result));
		return true;
	}
	std::string CreateTileset(CEditor *pEditor, const json_value &Arguments)
	{
		const auto &Tiles = Arguments["tiles"];
		const int TileSize = Arguments["tile_size"].type == json_integer ? Arguments["tile_size"].u.integer : 32;
		CImageInfo Image;
		Image.m_Width = Image.m_Height = TileSize * 16;
		Image.m_Format = CImageInfo::FORMAT_RGBA;
		Image.AllocateFillZero();
		for(unsigned i = 0; i < Tiles.u.object.length; ++i)
		{
			const auto &Entry = Tiles.u.object.values[i];
			int Index = 0;
			for(const char *p = Entry.name; *p; ++p)
			{
				if(*p < '0' || *p > '9' || Index > 255)
					return ToolError("Tile IDs must be 1..255");
				Index = Index * 10 + *p - '0';
			}
			if(Index < 1 || Index > 255)
				return ToolError("Tile IDs must be 1..255");
			const json_value &Value = *Entry.value;
			if(Value.type != json_array)
				return ToolError("Expected an RGBA color or pixel grid");
			const bool Solid = Value.u.array.length == 4 && Value[0].type == json_integer;
			if(!Solid && Value.u.array.length != (unsigned)TileSize)
				return ToolError("Pixel grid must match tile_size");
			for(int Y = 0; Y < TileSize; ++Y)
				for(int X = 0; X < TileSize; ++X)
				{
					if(!Solid && (Value[Y].type != json_array || Value[Y].u.array.length != (unsigned)TileSize))
						return ToolError("Pixel grid must match tile_size");
					const json_value &Color = Solid ? Value : Value[Y][X];
					if(Color.type != json_array || Color.u.array.length != 4)
						return ToolError("RGBA colors require four byte values");
					const size_t Pixel = ((Index / 16 * TileSize + Y) * Image.m_Width + Index % 16 * TileSize + X) * 4;
					for(int C = 0; C < 4; ++C)
					{
						if(Color[C].type != json_integer || Color[C].u.integer < 0 || Color[C].u.integer > 255)
							return ToolError("RGBA values must be 0..255");
						Image.m_pData[Pixel + C] = Color[C].u.integer;
					}
				}
		}
		const char *pPath = String(&Arguments["path"]);
		if(!pPath[0])
			return ToolError("path is required");
		IOHANDLE Existing = pEditor->Storage()->OpenFile(pPath, IOFLAG_READ, IStorage::TYPE_SAVE_OR_ABSOLUTE);
		if(Existing)
		{
			io_close(Existing);
			return ToolError("Atlas already exists; choose another path");
		}
		char aResolved[IO_MAX_PATH_LENGTH];
		IOHANDLE Output = pEditor->Storage()->OpenFile(pPath, IOFLAG_WRITE, IStorage::TYPE_SAVE_OR_ABSOLUTE, aResolved, sizeof(aResolved));
		if(!Output)
			return ToolError("Could not open atlas path");
		if(!CImageLoader::SavePng(Output, pPath, Image))
			return ToolError("Atlas PNG writing failed");
		return TextResult("{\"path\":" + Quote(aResolved) + "}");
	}
	bool HandleTool(CEditor *pEditor, CEditorMcpServer::CRequest &Request, const std::string &Name, const json_value &Arguments, const std::string &Id)
	{
		if(Name == "editor_create_tileset")
		{
			Request.m_Response = Rpc(Id, CreateTileset(pEditor, Arguments));
			return true;
		}
		const int MaxSize = Arguments["max_size"].type == json_integer ? Arguments["max_size"].u.integer : 1200;
		if(Name == "editor_asset_image" || Name == "editor_asset_audio")
		{
			const bool Image = Name == "editor_asset_image";
			const auto RawIndex = Arguments[Image ? "image" : "sound"].u.integer;
			const int Index = RawIndex <= INT_MAX ? (int)RawIndex : -1;
			const size_t Count = Image ? pEditor->Map()->m_vpImages.size() : pEditor->Map()->m_vpSounds.size();
			if(Index < 0 || (size_t)Index >= Count)
				Request.m_Response = Rpc(Id, ToolError("Asset index is out of range"));
			else if(Image)
			{
				auto &Source = *pEditor->Map()->m_vpImages[Index];
				if(!Source.m_pData || Source.m_Width * Source.m_Height > 16 * 1024 * 1024)
					Request.m_Response = Rpc(Id, ToolError("Asset is unavailable or exceeds preview limits; export it instead"));
				else
				{
					CImageInfo Copy = Source.DeepCopy();
					Request.m_Response = Rpc(Id, ImageResult(Copy, MaxSize, ",\"image\":" + std::to_string(Index)));
				}
			}
			else
			{
				auto &Sound = *pEditor->Map()->m_vpSounds[Index];
				if(Sound.m_DataSize > 64 * 1024 * 1024)
					Request.m_Response = Rpc(Id, ToolError("Audio exceeds preview limits; export it instead"));
				else
					Request.m_Response = Rpc(Id, MediaResult(Base64(Sound.m_pData, Sound.m_DataSize), "audio", "audio/ogg", "{\"sound\":" + std::to_string(Index) + ",\"bytes\":" + std::to_string(Sound.m_DataSize) + "}"));
			}
			return true;
		}
		std::vector<std::string> Results;
		std::string Error;
		if(Name == "editor_import_asset")
		{
			const std::string Kind = String(&Arguments["kind"]);
			const auto &Encoded = Arguments["data_base64"];
			std::vector<unsigned char> Data(Encoded.u.string.length / 4 * 3 + 3);
			const int Size = str_base64_decode(Data.data(), Data.size(), Encoded.u.string.ptr);
			if(Size < 0 || Size > 16 * 1024 * 1024)
			{
				Request.m_Response = Rpc(Id, ToolError("Invalid base64 or upload exceeds 16 MiB"));
				return true;
			}
			const std::string Path = TemporaryName(Kind == "image" ? ".png" : ".opus");
			char aResolved[IO_MAX_PATH_LENGTH];
			IOHANDLE File = pEditor->Storage()->OpenFile(Path.c_str(), IOFLAG_WRITE, IStorage::TYPE_SAVE, aResolved, sizeof(aResolved));
			if(!File)
			{
				Request.m_Response = Rpc(Id, ToolError("Could not create asset upload"));
				return true;
			}
			const bool Written = io_write(File, Data.data(), Size) == (unsigned)Size;
			io_close(File);
			const bool Replace = Arguments["replace"].type == json_integer;
			const std::string Commands = "[{\"op\":" + Quote(Kind + (Replace ? "_replace" : "_add")) + ",\"path\":" + Quote(aResolved) + ",\"name\":" + Encode(Arguments["name"]) + (Replace ? "," + Quote(Kind) + ":" + Encode(Arguments["replace"]) : "") + "}]";
			const bool Success = Written && Run(pEditor, Commands, Results, Error);
			(void)fs_remove(aResolved);
			Request.m_Response = Rpc(Id, Success ? TextResult("{\"index\":" + Results[0] + "}") : ToolError(Error.empty() ? "Asset upload failed" : Error));
			return true;
		}
		if(Name == "editor_viewport" || Name == "editor_overview")
		{
			if(Name == "editor_overview" && !Run(pEditor, "[{\"op\":\"view_fit\"}]", Results, Error))
			{
				Request.m_Response = Rpc(Id, ToolError(Error));
				return true;
			}
			Results.clear();
			auto Job = std::make_shared<CJob>();
			Job->m_Id = Id;
			Job->m_Path = TemporaryName(".png");
			Job->m_MaxSize = MaxSize;
			Job->m_IncludeUi = Arguments["include_ui"].type == json_boolean && Arguments["include_ui"].u.boolean;
			if(!Run(pEditor, "[{\"op\":\"screenshot\",\"path\":" + Quote(Job->m_Path) + "}]", Results, Error))
			{
				Request.m_Response = Rpc(Id, ToolError(Error));
				return true;
			}
			auto Capture = Parse(Results[0]);
			Job->m_Resolved = String(&(*Capture)["path"]);
			Job->m_X = json_int_get(&(*Capture)["viewport_x"]);
			Job->m_Y = json_int_get(&(*Capture)["viewport_y"]);
			Job->m_Width = json_int_get(&(*Capture)["viewport_width"]);
			Job->m_Height = json_int_get(&(*Capture)["viewport_height"]);
			Job->m_Result = "{\"x\":" + Encode((*Capture)["camera_x"]) + ",\"y\":" + Encode((*Capture)["camera_y"]) + ",\"zoom\":" + Encode((*Capture)["zoom"]) + "}";
			Request.m_pUserState = Job;
			return false;
		}
		std::string Commands;
		if(Name == "editor_commands")
			Commands = Encode(Arguments["operations"]);
		else
		{
			std::string Fields = Encode(Arguments);
			Commands = "[{\"op\":" + Quote(Name.substr(7)) + (Fields.size() > 2 ? "," + Fields.substr(1) : "}") + "]";
		}
		if(!Run(pEditor, Commands, Results, Error))
		{
			Request.m_Response = Rpc(Id, ToolError(Error, Results));
			return true;
		}
		if(Name == "editor_save")
		{
			auto Job = std::make_shared<CJob>();
			Job->m_Id = Id;
			Job->m_Save = true;
			Job->m_Path = String(&Arguments["path"]);
			auto Saved = Parse(Results[0]);
			Job->m_Resolved = String(&(*Saved)["path"]);
			Request.m_pUserState = Job;
			return false;
		}
		std::string Result = Results.empty() ? "null" : Results[0];
		if(Name == "editor_commands")
		{
			Result = "[";
			for(size_t i = 0; i < Results.size(); ++i)
				Result += (i ? "," : "") + Results[i];
			Result += "]";
		}
		Request.m_Response = Rpc(Id, TextResult(Result));
		return true;
	}
}

void UpdateEditorMcp(CEditor *pEditor)
{
	if(g_Config.m_ClEditorMcpAutostart)
	{
		g_Config.m_ClEditorMcpAutostart = 0; // tried once
		if(!pEditor->m_pMcpServer)
			pEditor->m_pMcpServer = std::make_shared<CEditorMcpServer>();
		if(!pEditor->m_pMcpServer->Running() && pEditor->m_pMcpServer->Start(g_Config.m_ClEditorMcpPort))
			g_Config.m_ClEditorMcpPort = pEditor->m_pMcpServer->Port();
	}
	if(g_Config.m_EdAutoTerrainRun[0] != '\0')
	{
		pEditor->RunAutoTerrain(g_Config.m_EdAutoTerrainRun);
		g_Config.m_EdAutoTerrainRun[0] = '\0';
	}
	if(g_Config.m_EdPackImagesRun[0] != '\0')
	{
		{
			const char *pArg = g_Config.m_EdPackImagesRun;
			if(!str_comp(pArg, "undo"))
				dbg_msg("pack", "undo from snapshot: %d", (int)pEditor->UndoFromSnapshot());
			else if(!str_comp(pArg, "redo"))
				dbg_msg("pack", "redo from snapshot: %d", (int)pEditor->RedoFromSnapshot());
			else if(!str_comp(pArg, "unused"))
				pEditor->FindUnused();
			else if(!str_comp(pArg, "quads"))
				pEditor->PackImages(-1, CEditor::PACK_QUADS);
			else if(!str_comp(pArg, "tilesets"))
				pEditor->PackImages(-1, CEditor::PACK_TILESETS);
			else if(!str_comp(pArg, "combine"))
				pEditor->PackImages(-1, CEditor::PACK_COMBINE);
			else if(str_startswith(pArg, "combine "))
				pEditor->PackNamedImages(pArg + 8, 0);
			else if(str_startswith(pArg, "arrange "))
				pEditor->PackNamedImages(pArg + 8, 1);
			else if(str_startswith(pArg, "tight "))
				pEditor->PackNamedImages(pArg + 6, 3);
			else if(str_startswith(pArg, "one "))
			{
				// one image by name, alone (like Pack > This image)
				for(int i = 0; i < (int)pEditor->Map()->m_vpImages.size(); i++)
					if(!str_comp(pEditor->Map()->m_vpImages[i]->m_aName, pArg + 4))
					{
						pEditor->PackImages(i, CEditor::PACK_QUADS);
						break;
					}
			}
			else if(str_startswith(pArg, "tiles "))
				pEditor->TileArrangeRun(pArg + 6);
			else if(str_startswith(pArg, "view "))
				pEditor->PackNamedImages(pArg + 5, 2);
			else if(str_startswith(pArg, "unused "))
				pEditor->PackNamedImages(pArg + 7, 4);
			else if(str_startswith(pArg, "arrcopy "))
				pEditor->PackNamedImages(pArg + 8, 6);
			else if(str_startswith(pArg, "arrdel "))
				pEditor->PackNamedImages(pArg + 7, 5);
			else
				pEditor->PackImages(!str_comp(pArg, "all") ? -1 : str_toint(pArg));
		}
		g_Config.m_EdPackImagesRun[0] = '\0';
	}
	if(g_Config.m_EdAutoruleRun[0] != '\0')
	{
		char aAction[sizeof(g_Config.m_EdAutoruleRun)];
		str_copy(aAction, g_Config.m_EdAutoruleRun);
		g_Config.m_EdAutoruleRun[0] = '\0';
		pEditor->AutoruleButton(!str_comp(aAction, "1") ? "press" : aAction);
	}
	if(g_Config.m_EdMapMoveRun[0] != '\0')
	{
		char aMsg[256];
		int DX = 0, DY = 0;
		const bool Fit = !str_comp(g_Config.m_EdMapMoveRun, "fit");
		if(!Fit)
			sscanf(g_Config.m_EdMapMoveRun, "%d %d", &DX, &DY);
		pEditor->MoveWholeMap(Fit, DX, DY, aMsg, sizeof(aMsg));
		dbg_msg("mapmove", "%s", aMsg);
		g_Config.m_EdMapMoveRun[0] = '\0';
	}
	if(g_Config.m_EdTeleCpRun[0] != '\0')
	{
		char aMsg[512];
		pEditor->TeleToCheckpoints(str_comp(g_Config.m_EdTeleCpRun, "-") ? g_Config.m_EdTeleCpRun : "", aMsg, sizeof(aMsg));
		dbg_msg("telecp", "%s", aMsg);
		g_Config.m_EdTeleCpRun[0] = '\0';
	}
	if(g_Config.m_EdGoresPartsRun[0] != '\0')
	{
		char aArgs[256];
		str_copy(aArgs, g_Config.m_EdGoresPartsRun);
		g_Config.m_EdGoresPartsRun[0] = '\0';
		pEditor->RunGoresParts(aArgs);
	}
	if(g_Config.m_EdDragPartsRun[0] != '\0')
	{
		pEditor->RunDragParts(g_Config.m_EdDragPartsRun);
		g_Config.m_EdDragPartsRun[0] = '\0';
	}
	pEditor->UpdateRaceParts();
	pEditor->UpdateSpeedParts();
	if(g_Config.m_EdSpeedPartsRun[0] != '\0')
	{
		char aArgs[512];
		str_copy(aArgs, g_Config.m_EdSpeedPartsRun);
		g_Config.m_EdSpeedPartsRun[0] = '\0';
		if(pEditor->Storage()->FileExists("pack_tools_on.txt", IStorage::TYPE_ALL)) // Speed parts: the user's own copy only
			pEditor->RunSpeedParts(aArgs);
	}
	if(g_Config.m_EdCopiesRun[0] != '\0')
	{
		// test: "x y stepx stepy count": copies of the brush on the selected layers after the object at x y
		int X, Y, Sx, Sy, Count;
		if(sscanf(g_Config.m_EdCopiesRun, "%d %d %d %d %d", &X, &Y, &Sx, &Sy, &Count) == 5)
		{
			std::vector<std::shared_ptr<CLayer>> vpTargets;
			for(size_t i = 0; i < pEditor->Map()->m_vSelectedLayers.size(); i++)
				if(auto pLayer = pEditor->Map()->SelectedLayer(i))
					vpTargets.push_back(pLayer);
			pEditor->PlaceBrushCopies(vpTargets, pEditor->m_pBrush->m_vpLayers, ivec2(X, Y), ivec2(Sx, Sy), Count);
		}
		g_Config.m_EdCopiesRun[0] = '\0';
	}
	if(g_Config.m_EdCopyAreasRun[0] != '\0')
	{
		// test: "x0 y0 x1 y1 [...]" areas into the brush with the copy areas tool
		pEditor->m_DoodadTool.m_vAreas.clear();
		int a[4], n = 0;
		for(const char *p = g_Config.m_EdCopyAreasRun; *p;)
		{
			char *pEnd;
			const long v = strtol(p, &pEnd, 10);
			if(pEnd == p)
			{
				p++;
				continue;
			}
			a[n++] = (int)v;
			p = pEnd;
			if(n == 4)
			{
				pEditor->m_DoodadTool.m_vAreas.push_back(CDoodadTool::SArea{a[0], a[1], a[2], a[3]});
				n = 0;
			}
		}
		pEditor->CopyAreasToBrush();
		g_Config.m_EdCopyAreasRun[0] = '\0';
	}
	if(g_Config.m_EdRacePartsRun[0] != '\0')
	{
		pEditor->RunRaceParts(g_Config.m_EdRacePartsRun);
		g_Config.m_EdRacePartsRun[0] = '\0';
	}
	if(pEditor->m_pMcpServer && pEditor->m_pMcpServer->Running())
		pEditor->m_pMcpServer->Update([&](CEditorMcpServer::CRequest &Request) {
			if(Request.m_pUserState)
				return FinishJob(pEditor, Request);
			return EditorMcp::Dispatch(Request, [&](const std::string &Name, const json_value &Arguments, const std::string &Id, CEditorMcpServer::CRequest &Message) {
				return HandleTool(pEditor, Message, Name, Arguments, Id);
			});
		});
}

// the MCP window (from Teero888/ddnet_editor_mcp popups.cpp)
CUi::EPopupMenuFunctionResult CEditor::PopupMcp(void *pContext, CUIRect View, bool Active)
{
	CEditor *pEditor = static_cast<CEditor *>(pContext);
	if(!pEditor->m_pMcpServer)
		pEditor->m_pMcpServer = std::make_shared<CEditorMcpServer>();
	auto &Server = *pEditor->m_pMcpServer;
	View.Margin(6.0f, &View);
	CUIRect Row, Label, Field;
	View.HSplitTop(22.0f, &Row, &View);
	pEditor->Ui()->DoLabel(&Row, Server.Running() ? "MCP server is running on this computer." : "Start the server.", 10.0f, TEXTALIGN_ML);
	View.HSplitTop(22.0f, &Row, &View);
	Row.VSplitLeft(45.0f, &Label, &Field);
	pEditor->Ui()->DoLabel(&Label, "Port", 11.0f, TEXTALIGN_ML);
	Field.VSplitLeft(80.0f, &Field, nullptr);
	static CLineInputNumber s_Port;
	static int s_LastPort = -1;
	if(s_LastPort != g_Config.m_ClEditorMcpPort)
	{
		s_Port.SetInteger(g_Config.m_ClEditorMcpPort);
		s_LastPort = g_Config.m_ClEditorMcpPort;
	}
	if(Server.Running())
	{
		char aPort[16];
		str_format(aPort, sizeof(aPort), "%d", Server.Port());
		pEditor->Ui()->DoLabel(&Field, aPort, 11.0f, TEXTALIGN_ML);
	}
	else
		pEditor->DoEditBox(&s_Port, &Field, 11.0f, IGraphics::CORNER_ALL, "Choose the TCP port for your agent's MCP connection.");
	View.HSplitTop(5.0f, nullptr, &View);
	View.HSplitTop(22.0f, &Row, &View);
	Row.VSplitLeft(110.0f, &Field, nullptr);
	static int s_Toggle;
	if(pEditor->DoButton_Editor(&s_Toggle, Server.Running() ? "Stop MCP server" : "Start MCP server", 0, &Field, BUTTONFLAG_LEFT, "Starting the server allows connected agents to call editor tools. It does not edit the map."))
	{
		if(Server.Running())
			Server.Stop();
		else if(Server.Start(s_Port.GetInteger()))
		{
			g_Config.m_ClEditorMcpPort = Server.Port();
			s_LastPort = g_Config.m_ClEditorMcpPort;
		}
	}
	View.HSplitTop(8.0f, nullptr, &View);
	View.HSplitTop(20.0f, &Row, &View);
	char aUrl[96];
	str_format(aUrl, sizeof(aUrl), "http://127.0.0.1:%d/mcp", Server.Running() ? Server.Port() : g_Config.m_ClEditorMcpPort);
	pEditor->Ui()->DoLabel(&Row, aUrl, 11.0f, TEXTALIGN_ML);
	View.HSplitTop(22.0f, &Row, &View);
	CUIRect CopyUrl, CopyConfig;
	Row.VSplitLeft(100.0f, &CopyUrl, &Row);
	Row.VSplitLeft(6.0f, nullptr, &Row);
	Row.VSplitLeft(140.0f, &CopyConfig, nullptr);
	static int s_CopyUrl, s_CopyConfig;
	if(pEditor->DoButton_Editor(&s_CopyUrl, "Copy URL", 0, &CopyUrl, BUTTONFLAG_LEFT, "Paste this URL into your agent's HTTP MCP connection settings."))
		pEditor->Input()->SetClipboardText(aUrl);
	if(pEditor->DoButton_Editor(&s_CopyConfig, "Copy MCP configuration", 0, &CopyConfig, BUTTONFLAG_LEFT, "Copy a JSON configuration for MCP clients that use mcpServers."))
	{
		char aConfig[256];
		str_format(aConfig, sizeof(aConfig), "{\"mcpServers\":{\"ddnet-editor\":{\"url\":\"%s\"}}}", aUrl);
		pEditor->Input()->SetClipboardText(aConfig);
	}
	View.HSplitTop(6.0f, nullptr, &View);
	View.HSplitTop(18.0f, &Row, &View);
	char aStatus[128];
	str_format(aStatus, sizeof(aStatus), "%u MCP requests received. Keep the editor open.", Server.RequestCount());
	pEditor->Ui()->DoLabel(&Row, Server.Error().empty() ? aStatus : Server.Error().c_str(), 10.0f, TEXTALIGN_ML);
	View.HSplitTop(18.0f, &Row, &View);
	pEditor->Ui()->DoLabel(&Row, "Transport: Streamable HTTP. Stops when you leave the editor.", 10.0f, TEXTALIGN_ML);
	return CUi::POPUP_KEEP_OPEN;
}
