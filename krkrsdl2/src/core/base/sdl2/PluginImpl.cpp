//---------------------------------------------------------------------------
/*
	TVP2 ( T Visual Presenter 2 )  A script authoring tool
	Copyright (C) 2000 W.Dee <dee@kikyou.info> and contributors

	See details of license at "license.txt"
*/
//---------------------------------------------------------------------------
// "Plugins" class implementation / Service for plug-ins
//---------------------------------------------------------------------------
#include "tjsCommHead.h"

#include <algorithm>
#include <functional>
#include "ScriptMgnIntf.h"
#include "MenuItemIntf.h"
#include "PluginImpl.h"
#include "StorageImpl.h"
#include "GraphicsLoaderImpl.h"

#include "MsgImpl.h"
#include "SysInitIntf.h"

#include "tjsHashSearch.h"
#include "EventIntf.h"
#include "TransIntf.h"
#include "tjsArray.h"
#include "tjsDictionary.h"
#include "DebugIntf.h"
#ifdef KRKRSDL2_ENABLE_PLUGINS
#include "FuncStubs.h"
#endif
#include "tjs.h"

#ifdef _WIN32
#if 0
#ifdef TVP_SUPPORT_OLD_WAVEUNPACKER
	#include "oldwaveunpacker.h"
#endif
#endif

#pragma pack(push, 8)
	///  tvpsnd.h needs packing size of 8
	#include "tvpsnd.h"
#pragma pack(pop)

#if 0
#ifdef TVP_SUPPORT_KPI
	#include "kmp_pi.h"
#endif
#endif
#endif

#include "FilePathUtil.h"
#include "Application.h"
#include "SysInitImpl.h"
#include <set>

#ifdef KRKRSDL2_ENABLE_EMOTEPLAYER
#include "ncbind/ncbind.hpp"
extern "C" void krkrsdl2_link_emoteplayer_plugin();
#endif
// Static-archive anchor for the layerExBTOA built-in (see layerexbtoa).
extern "C" void krkrsdl2_link_layerexbtoa_plugin();
extern "C" void krkrsdl2_link_layerexraster_plugin();
extern "C" void krkrsdl2_link_layereximage_plugin();
extern "C" void krkrsdl2_link_scriptsex_plugin();
extern "C" void krkrsdl2_link_shrinkcopy_plugin();
extern "C" void krkrsdl2_link_layerexsave_plugin();
extern "C" void krkrsdl2_link_layerexdraw_plugin();
extern "C" void krkrsdl2_link_extrans_plugin();
// Static-archive anchors for the Kirikiroid2-compatible built-ins.
extern "C" void krkrsdl2_link_dirlist_plugin();
extern "C" void krkrsdl2_link_getabout_plugin();
extern "C" void krkrsdl2_link_addfont_plugin();
extern "C" void krkrsdl2_link_fftgraph_plugin();
extern "C" void krkrsdl2_link_win32dialog_plugin();
extern "C" void krkrsdl2_link_varfile_plugin();
extern "C" void krkrsdl2_link_savestruct_plugin();
extern "C" void krkrsdl2_link_getsample_plugin();
extern "C" void krkrsdl2_link_wutcwf_plugin();
extern "C" void krkrsdl2_link_wfbasiceffect_plugin();
extern "C" void krkrsdl2_link_wftypicaldsp_plugin();
extern "C" void krkrsdl2_link_wumultitrack_plugin();
#ifdef KRKRSDL2_ENABLE_ALPHAMOVIE
extern "C" void krkrsdl2_link_alphamovie_plugin();
#endif


//---------------------------------------------------------------------------
// export table
//---------------------------------------------------------------------------
#ifdef KRKRSDL2_ENABLE_PLUGINS
static tTJSHashTable<ttstr, void *> TVPExportFuncs;
static bool TVPExportFuncsInit = false;
#endif
void TVPAddExportFunction(const char *name, void *ptr)
{
#ifdef KRKRSDL2_ENABLE_PLUGINS
	TVPExportFuncs.Add(name, ptr);
#endif
}
void TVPAddExportFunction(const tjs_char *name, void *ptr)
{
#ifdef KRKRSDL2_ENABLE_PLUGINS
	TVPExportFuncs.Add(name, ptr);
#endif
}
#ifdef KRKRSDL2_ENABLE_PLUGINS
static void TVPInitExportFuncs()
{
	if(TVPExportFuncsInit) return;
	TVPExportFuncsInit = true;


	// Export functions
	TVPExportFunctions();
}
//---------------------------------------------------------------------------
struct tTVPFunctionExporter : iTVPFunctionExporter
{
	bool TJS_INTF_METHOD QueryFunctions(const tjs_char **name, void **function,
		tjs_uint count);
	bool TJS_INTF_METHOD QueryFunctionsByNarrowString(const char **name,
		void **function, tjs_uint count);
} static TVPFunctionExporter;
//---------------------------------------------------------------------------
bool TJS_INTF_METHOD tTVPFunctionExporter::QueryFunctions(const tjs_char **name, void **function,
		tjs_uint count)
{
	// retrieve function table by given name table.
	// return false if any function is missing.
	bool ret = true;
	ttstr tname;
	for(tjs_uint i = 0; i<count; i++)
	{
		tname = name[i];
		void ** ptr = TVPExportFuncs.Find(tname);
		if(ptr)
			function[i] = *ptr;
		else
			function[i] = NULL, ret= false;
	}
	return ret;
}
//---------------------------------------------------------------------------
bool TJS_INTF_METHOD tTVPFunctionExporter::QueryFunctionsByNarrowString(
	const char **name, void **function, tjs_uint count)
{
	// retrieve function table by given name table.
	// return false if any function is missing.
	bool ret = true;
	ttstr tname;
	for(tjs_uint i = 0; i<count; i++)
	{
		tname = name[i];
		void ** ptr = TVPExportFuncs.Find(tname);
		if(ptr)
			function[i] = *ptr;
		else
			function[i] = NULL, ret= false;
	}
	return ret;
}
//---------------------------------------------------------------------------
extern "C" iTVPFunctionExporter * TVPGetFunctionExporter()
{
	// for external applications
	TVPInitExportFuncs();
    return &TVPFunctionExporter;
}
//---------------------------------------------------------------------------
#endif


//---------------------------------------------------------------------------
void TVPThrowPluginUnboundFunctionError(const char *funcname)
{
	TVPThrowExceptionMessage(TVPPluginUnboundFunctionError, funcname);
}
//---------------------------------------------------------------------------
void TVPThrowPluginUnboundFunctionError(const tjs_char *funcname)
{
	TVPThrowExceptionMessage(TVPPluginUnboundFunctionError, funcname);
}
//---------------------------------------------------------------------------




//---------------------------------------------------------------------------
// implementation of IStorageProvider
//---------------------------------------------------------------------------
class tTVPStorageProvider : public ITSSStorageProvider
{
	HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void **ppvObjOut)
	{
		if(!ppvObjOut) return E_INVALIDARG;

		*ppvObjOut = NULL;
		if(!memcmp(&iid, &IID_IUnknown, 16))
			*ppvObjOut = (IUnknown*)this;
		else if(!memcmp(&iid, &IID_ITSSStorageProvider, 16))
			*ppvObjOut = (ITSSStorageProvider*)this;

		if(*ppvObjOut)
		{
			AddRef();
			return S_OK;
		}
		return E_NOINTERFACE;
	}

	ULONG STDMETHODCALLTYPE AddRef(void) { return 1; }
	ULONG STDMETHODCALLTYPE Release(void) { return 1; }

	HRESULT STDMETHODCALLTYPE GetStreamForRead(
		TSS_LPWSTR url,
		IUnknown * *stream);

	HRESULT STDMETHODCALLTYPE GetStreamForWrite(
		TSS_LPWSTR url,
		IUnknown * *stream) { return E_NOTIMPL; }

	HRESULT STDMETHODCALLTYPE GetStreamForUpdate(
		TSS_LPWSTR url,
		IUnknown * *stream) { return E_NOTIMPL; }
};
//---------------------------------------------------------------------------
HRESULT STDMETHODCALLTYPE tTVPStorageProvider::GetStreamForRead(
		TSS_LPWSTR url,
		IUnknown * *stream)
{
	tTJSBinaryStream *stream0;
	try
	{
		stream0 = TVPCreateStream(url);
	}
	catch(...)
	{
		return E_FAIL;
	}

	IUnknown *istream = (IUnknown*)(IStream*)new tTVPIStreamAdapter(stream0);
	*stream = istream;

	return S_OK;
}
//---------------------------------------------------------------------------



#ifdef KRKRSDL2_ENABLE_PLUGINS
//---------------------------------------------------------------------------
// Plug-ins management
//---------------------------------------------------------------------------
struct tTVPPlugin
{
	ttstr Name;
	void *Instance = nullptr;

	tTVPPluginHolder *Holder = nullptr;

#ifdef _WIN32
	bool IsSusiePicturePlugin; // Susie picture plugins are managed in GraphicsLoaderImpl.cpp
	bool IsSusieArchivePlugin; // Susie archive plugins are managed in SusieArchive.cpp
#endif

	ITSSModule *TSSModule = nullptr;

#if 0
#ifdef TVP_SUPPORT_KPI
	KMPMODULE *KMPModule;
#endif
#endif

	tTVPV2LinkProc V2Link = nullptr;
	tTVPV2UnlinkProc V2Unlink = nullptr;


	tTVPGetModuleInstanceProc GetModuleInstance = nullptr;
#if 0
	tTVPGetModuleThreadModelProc GetModuleThreadModel = nullptr;
	tTVPShowConfigWindowProc ShowConfigWindow = nullptr;
	tTVPCanUnloadNowProc CanUnloadNow = nullptr;
#ifdef TVP_SUPPORT_OLD_WAVEUNPACKER
	tTVPCreateWaveUnpackerProc CreateWaveUnpacker = nullptr;
#endif

#ifdef TVP_SUPPORT_KPI
	pfnGetKMPModule GetKMPModule = nullptr
#endif
#endif

	std::vector<ttstr> SupportedExts;

	tTVPPlugin(const ttstr & name, ITSSStorageProvider *storageprovider);
	~tTVPPlugin();

	bool Uninit();
};
//---------------------------------------------------------------------------
tTVPPlugin::tTVPPlugin(const ttstr & name, ITSSStorageProvider *storageprovider)
{
	Name = name;

	Instance = NULL;
	Holder = new tTVPPluginHolder(name);
	std::string filename;
	if (TVPUtf16ToUtf8(filename, Holder->GetLocalName().AsStdString()))
	{
		if (TVPCheckExistentLocalFile(Holder->GetLocalName()))
		{
			Instance = SDL_LoadObject(filename.c_str());
		}
	}

	if(!Instance)
	{
		if (Holder != NULL)
		{
			delete Holder;
		}
		TVPThrowExceptionMessage(TVPCannotLoadPlugin, name);
	}

	try
	{
		// retrieve each functions
		V2Link = (tTVPV2LinkProc)
			SDL_LoadFunction(Instance, "V2Link");
		V2Unlink = (tTVPV2UnlinkProc)
			SDL_LoadFunction(Instance, "V2Unlink");

		GetModuleInstance = (tTVPGetModuleInstanceProc)
			SDL_LoadFunction(Instance, "GetModuleInstance");
#if 0
		GetModuleThreadModel = (tTVPGetModuleThreadModelProc)
			SDL_LoadFunction(Instance, "GetModuleThreadModel");
		ShowConfigWindow = (tTVPShowConfigWindowProc)
			SDL_LoadFunction(Instance, "ShowConfigWindow");
		CanUnloadNow = (tTVPCanUnloadNowProc)
			SDL_LoadFunction(Instance, "CanUnloadNow");
#ifdef TVP_SUPPORT_OLD_WAVEUNPACKER
		CreateWaveUnpacker = (tTVPCreateWaveUnpackerProc)
			SDL_LoadFunction(Instance, "CreateWaveUnpacker");
#endif

#ifdef TVP_SUPPORT_KPI
		GetKMPModule = (pfnGetKMPModule)
			SDL_LoadFunction(Instance, SZ_KMP_GETMODULE);
#endif
#endif

		// link
		if(V2Link)
		{
			V2Link(TVPGetFunctionExporter());
		}

#ifdef _WIN32
		// retrieve ModuleInstance
		// Susie Plug-in check
		if(SDL_LoadFunction(Instance, "GetPicture"))
		{
			IsSusiePicturePlugin = true;
			TVPLoadPictureSPI(Instance);
			return;
		}
		if(SDL_LoadFunction(Instance, "GetFile"))
		{
			IsSusieArchivePlugin = true;
			TVPLoadArchiveSPI(Instance);
			return;
		}
#endif

		if(GetModuleInstance)
		{
			TSS_HWND mainwin = NULL;
#ifdef _WIN32
			mainwin = Application->GetHandle();
#endif
			HRESULT hr = GetModuleInstance(&TSSModule, storageprovider,
				 NULL, mainwin);
			if(FAILED(hr) || TSSModule == NULL)
				TVPThrowExceptionMessage(TVPCannotLoadPlugin, name);

			// get supported extensions
			TSS_ULONG index = 0;
			while(true)
			{
				tjs_char mediashortname[33];
				tjs_char buf[256];
				HRESULT hr = TSSModule->GetSupportExts(index,
					mediashortname, buf, 255);
				if(hr == S_OK)
					SupportedExts.push_back(ttstr(buf).AsLowerCase());
				else
					break;
				index ++;
			}
		}


#if 0
#ifdef TVP_SUPPORT_KPI
		// retrieve KbMediaPlayer Plug-in module instance
		if(GetKMPModule)
		{
			KMPModule = GetKMPModule();
			if(KMPModule->dwVersion != 100)
				TVPThrowExceptionMessage(TVPCannotLoadPlugin, name +
					TJS_W(" (invalid version)"));
			if(!KMPModule->dwReentrant)
				TVPThrowExceptionMessage(TVPCannotLoadPlugin, name +
					TJS_W(" (is not re-entrant)"));

			if(KMPModule->Init) KMPModule->Init();
		}
#endif
#endif
	}
	catch(...)
	{
		if (Instance != NULL)
		{
			SDL_UnloadObject(Instance);
			Instance = NULL;
		}
		if (Holder != NULL)
		{
			delete Holder;
			Holder = NULL;
		}
		throw;
	}
}
//---------------------------------------------------------------------------
tTVPPlugin::~tTVPPlugin()
{
}
//---------------------------------------------------------------------------
bool tTVPPlugin::Uninit()
{
	tTJS *tjs = TVPGetScriptEngine();
	if(tjs) tjs->DoGarbageCollection(); // to release unused objects

	if(V2Unlink)
	{
 		if(TJS_FAILED(V2Unlink())) return false;
	}
#ifdef _WIN32
#if 0
#ifdef TVP_SUPPORT_KPI
	if(KMPModule) if(KMPModule->Deinit) KMPModule->Deinit();
#endif
#endif
	if(TSSModule) TSSModule->Release();
#ifdef _WIN32
	if(IsSusiePicturePlugin) TVPUnloadPictureSPI(Instance);
	if(IsSusieArchivePlugin) TVPUnloadArchiveSPI(Instance);
#endif
#endif

	if (Instance != NULL)
	{
		SDL_UnloadObject(Instance);
		Instance = NULL;
	}
	if (Holder != NULL)
	{
		delete Holder;
		Holder = NULL;
	}
	return true;
}
#endif
//---------------------------------------------------------------------------



//---------------------------------------------------------------------------
#ifdef KRKRSDL2_ENABLE_PLUGINS
bool TVPPluginUnloadedAtSystemExit = false;
typedef std::vector<tTVPPlugin*> tTVPPluginVectorType;
#endif
struct tTVPPluginVectorStruc
{
#ifdef KRKRSDL2_ENABLE_PLUGINS
	tTVPPluginVectorType Vector;
#endif
	tTVPStorageProvider StorageProvider;
} static TVPPluginVector;
#ifdef KRKRSDL2_ENABLE_PLUGINS
static void TVPDestroyPluginVector(void)
{
	// state all plugins are to be released
	TVPPluginUnloadedAtSystemExit = true;

	// delete all objects
	tTVPPluginVectorType::iterator i;
	while(TVPPluginVector.Vector.size())
	{
		i = TVPPluginVector.Vector.end() - 1;
		try
		{
			(*i)->Uninit();
			delete *i;
		}
		catch(...)
		{
		}
		TVPPluginVector.Vector.pop_back();
	}
}
tTVPAtExit TVPDestroyPluginVectorAtExit
	(TVP_ATEXIT_PRI_RELEASE, TVPDestroyPluginVector);
#endif
//---------------------------------------------------------------------------
static bool TVPPluginLoading = false;
#ifdef __SWITCH__
// Follow Kirikiroid2's InternalPlugins.cpp / PluginImpl.cpp: availability is
// the set of actual registrations, never the set of attempted DLL loads.
static std::set<ttstr> ns_builtin_plugins;
static std::set<ttstr> ns_unavailable_plugins;
// Populated by the ncbind auto-register table (see plugins/ncbind/ncbind.cpp);
// used to confirm that a statically linked module really registered.
extern std::set<ttstr> TVPRegisteredPlugins;
static bool TVPHasSwitchBuiltin(const ttstr& name)
{
	const tjs_char* class_name = nullptr;
#ifdef KRKRSDL2_ENABLE_KAGPARSER
	if (name == TJS_W("kagparser.dll")) class_name = TJS_W("KAGParser");
#endif
#ifdef KRKRSDL2_ENABLE_CSVPARSER
	if (name == TJS_W("csvparser.dll")) class_name = TJS_W("CSVParser");
#endif
#ifdef KRKRSDL2_ENABLE_PSBFILE
	if (name == TJS_W("psbfile.dll")) class_name = TJS_W("PSBFile");
#endif
#ifdef KRKRSDL2_ENABLE_TEXTRENDER
	if (name == TJS_W("textrender.dll")) class_name = TJS_W("TextRenderBase");
#endif
	if (class_name)
	{
		iTJSDispatch2* global = TVPGetScriptDispatch();
		if (!global) return false;
		tTJSVariant value;
		const bool present = TJS_SUCCEEDED(global->PropGet(0, class_name, nullptr, &value, global)) &&
			value.Type() == tvtObject && value.AsObjectNoAddRef();
		global->Release();
		return present;
	}
	// Codec plugin names are fulfilled by the core's registered decoders.
#ifdef TVP_OPUS_DECODER_IMPLEMENT
	if (name == TJS_W("wuopus.dll")) return true;
#endif
	// Plugins that attach members instead of registering a class (or that only
	// register a storage media) cannot be detected through the global object;
	// their registration is static, so the name alone means "available".
	if (name == TJS_W("layerstwcopy.dll") || // Layer.stitchWrappedCopy (core binding)
		name == TJS_W("varfile.dll") ||   // var:// storage media
		name == TJS_W("getabout.dll") ||  // System.getAboutString
		name == TJS_W("addfont.dll") ||   // System.addFont
		name == TJS_W("fftgraph.dll") ||  // drawFFTGraph (stub)
		name == TJS_W("dirlist.dll") ||   // getDirList
		name == TJS_W("getsample.dll") || // WaveSoundBuffer.sampleValue (lip-sync)
		name == TJS_W("wutcwf.dll") ||    // .tcwf wave decoder
		name == TJS_W("savestruct.dll") || // Dictionary/Array struct serialisation
		// fstat.dll registers its members on Storages rather than a class of its
		// own (see TVPStoragesFstatDict in StorageIntf.cpp).  The file-existence
		// probe has always answered yes for it, so without this entry a title got
		// "the plugin exists" from Storages and "unavailable" from Plugins.link --
		// two different answers about the same plugin.
		name == TJS_W("fstat.dll"))
		return true;
	return false;
}

bool krkrsdl2_is_builtin_plugin_name(const ttstr & short_name)
{
	// Storage-level visibility for statically-linked plugins.  Games gate their
	// subsystems on FILE-EXISTENCE PROBES of plugin names before Plugins.link;
	// the built-ins have no file behind them, so those probes must be answered
	// here (see TVPGetPlacedPath in StorageIntf.cpp).  Lower-cased short name.
#ifdef KRKRSDL2_ENABLE_ALPHAMOVIE
	if (short_name == TJS_W("alphamovie.dll")) return true;
#endif
	if (short_name == TJS_W("emoteplayer.dll") ||
		short_name == TJS_W("motionplayer.dll") ||
		short_name == TJS_W("emotedriver.dll") ||
		short_name == TJS_W("layerexbtoa.dll") ||
		short_name == TJS_W("layerexraster.dll") ||
		short_name == TJS_W("layereximage.dll") ||
		short_name == TJS_W("scriptsex.dll") ||
		short_name == TJS_W("shrinkcopy.dll") ||
		short_name == TJS_W("layerexsave.dll") ||
		short_name == TJS_W("layerexdraw.dll") ||
		// extrans.dll registers transition providers rather than a script class,
		// so nothing answers the class probe; its KAG-visible names (wave,
		// mosaic, turn, rotate*) are resolved by TransIntf.cpp at transition
		// time.
		short_name == TJS_W("extrans.dll") ||
		short_name == TJS_W("varfile.dll") ||
		short_name == TJS_W("getabout.dll") ||
		short_name == TJS_W("addfont.dll") ||
		short_name == TJS_W("fftgraph.dll") ||
		short_name == TJS_W("dirlist.dll") ||
		short_name == TJS_W("getsample.dll") ||
		short_name == TJS_W("wutcwf.dll") ||
		short_name == TJS_W("wfbasiceffect.dll") ||
		short_name == TJS_W("wftypicaldsp.dll") ||
		short_name == TJS_W("wumultitrack.dll") ||
		short_name == TJS_W("win32dialog.dll") ||
		short_name == TJS_W("savestruct.dll") ||
		// fstat.dll: the read-only half of krkrsdl3's plugins/fstat.cpp is
		// implemented on the Storages class itself (see TVPStoragesFstatDict in
		// StorageIntf.cpp), so the probe answer has to match what a title gets
		// when it links the real plugin on desktop.
		short_name == TJS_W("fstat.dll"))
		return true;
	return TVPHasSwitchBuiltin(short_name);
}

// Ending a game session drops every global that session added (see
// sessionglobals_drop.tjs), which takes the plugin-provided classes with it.
// ncbind keeps its own per-class record and refuses to register a name twice
// ("Already registerd class."), so unload them here: Unregist removes the class
// from the script global and clears that record, and forgetting the name lets
// the next game's Plugins.link register them again into the fresh global set.
void TVPUnloadBuiltinPlugins()
{
	TVPUnregisterMenuPlugin();
	ncbAutoRegister::AllUnregist();
	TVPRegisteredPlugins.clear();
	ns_builtin_plugins.clear();
	ns_unavailable_plugins.clear();
}
#endif
void TVPLoadPlugin(const ttstr & name)
{
#ifdef __SWITCH__
	const ttstr short_name = TVPExtractStorageName(name).AsLowerCase();
    // menu.dll remains opt-in. Advertising it as an existing storage would
    // make KAGEX switch from its own script tree to the native one at boot.
    if(short_name == TJS_W("menu.dll")) {
        TVPRegisterMenuPlugin();
        if(ns_builtin_plugins.insert(short_name).second)
            TVPAddLog(TJS_W("(info) loaded built-in plugin: menu.dll"));
        return;
    }
#ifdef KRKRSDL2_ENABLE_ALPHAMOVIE
	if (short_name == TJS_W("alphamovie.dll"))
	{
		krkrsdl2_link_alphamovie_plugin();
		ncbAutoRegister::LoadModule(short_name);
		if (TVPRegisteredPlugins.find(short_name) != TVPRegisteredPlugins.end())
		{
			if (ns_builtin_plugins.insert(short_name).second)
				TVPAddLog(TJS_W("(info) loaded built-in plugin: alphamovie.dll"));
			return;
		}
	}
#endif
#ifdef KRKRSDL2_ENABLE_EMOTEPLAYER
	// Games refer to the E-mote KAG integration by several DLL names
	// (Yuzusoft titles use motionplayer.dll, others emoteplayer.dll).
	// Both resolve to the single statically-linked module registered as
	// emoteplayer.dll; without the alias the Motion/EmotePlayer classes
	// never register and E-mote games abort during KAG boot.
	ttstr emote_module = short_name;
	if (emote_module == TJS_W("motionplayer.dll") ||
		emote_module == TJS_W("emotedriver.dll"))
		emote_module = TJS_W("emoteplayer.dll");
	// Force registration records into the static link before LoadModule.
	krkrsdl2_link_emoteplayer_plugin();
	ncbAutoRegister::LoadModule(emote_module);
	if (TVPRegisteredPlugins.find(emote_module) != TVPRegisteredPlugins.end())
	{
		if (ns_builtin_plugins.insert(short_name).second)
			TVPAddLog(ttstr(TJS_W("(info) loaded built-in plugin: ")) + short_name);
		return;
	}
#endif
	if (TVPHasSwitchBuiltin(short_name))
	{
		if (ns_builtin_plugins.insert(short_name).second)
			TVPAddLog(ttstr(TJS_W("(info) loaded built-in plugin: ")) + short_name);
		return;
	}
	// Kirikiroid2-compatible built-ins that register through ncbind (member
	// attachments, a global function or a storage media) instead of a class the
	// global object could be probed for.  Force the translation units out of
	// the static archive, then run whatever the module table holds.
	{
		krkrsdl2_link_dirlist_plugin();
		krkrsdl2_link_getabout_plugin();
		krkrsdl2_link_addfont_plugin();
		krkrsdl2_link_fftgraph_plugin();
		krkrsdl2_link_win32dialog_plugin();
		krkrsdl2_link_varfile_plugin();
		krkrsdl2_link_savestruct_plugin();
		krkrsdl2_link_getsample_plugin();
		krkrsdl2_link_wutcwf_plugin();
		krkrsdl2_link_wfbasiceffect_plugin();
		krkrsdl2_link_wftypicaldsp_plugin();
		krkrsdl2_link_wumultitrack_plugin();
		krkrsdl2_link_scriptsex_plugin();
		krkrsdl2_link_layerexdraw_plugin();
		krkrsdl2_link_extrans_plugin();
		if (short_name == TJS_W("dirlist.dll") ||
			short_name == TJS_W("getabout.dll") ||
			short_name == TJS_W("addfont.dll") ||
			short_name == TJS_W("fftgraph.dll") ||
			short_name == TJS_W("win32dialog.dll") ||
			short_name == TJS_W("varfile.dll") ||
			short_name == TJS_W("savestruct.dll") ||
			short_name == TJS_W("getsample.dll") ||
			short_name == TJS_W("wutcwf.dll") ||
			short_name == TJS_W("wfbasiceffect.dll") ||
			short_name == TJS_W("wftypicaldsp.dll") ||
			short_name == TJS_W("wumultitrack.dll") ||
			short_name == TJS_W("scriptsex.dll") ||
			short_name == TJS_W("layerexdraw.dll") ||
			short_name == TJS_W("extrans.dll"))
		{
			ncbAutoRegister::LoadModule(short_name);
			if (TVPRegisteredPlugins.find(short_name) != TVPRegisteredPlugins.end())
			{
				if (ns_builtin_plugins.insert(short_name).second)
					TVPAddLog(ttstr(TJS_W("(info) loaded built-in plugin: ")) + short_name);
				return;
			}
		}
	}
	// These plugins attach extension functions directly to the Layer class
	// rather than registering a new class, so their presence
	// cannot be detected through TVPHasSwitchBuiltin.  Route it through the
	// ncbind auto-register table like the E-mote module.
	if (short_name == TJS_W("layerexbtoa.dll") || short_name == TJS_W("layerexraster.dll") ||
		short_name == TJS_W("layereximage.dll") || short_name == TJS_W("shrinkcopy.dll") ||
		short_name == TJS_W("layerexsave.dll"))
	{
		// Force the translation unit out of the static archive first.
		if (short_name == TJS_W("layerexraster.dll"))
			krkrsdl2_link_layerexraster_plugin();
		else if (short_name == TJS_W("layereximage.dll"))
			krkrsdl2_link_layereximage_plugin();
		else if (short_name == TJS_W("shrinkcopy.dll"))
			krkrsdl2_link_shrinkcopy_plugin();
		else if (short_name == TJS_W("layerexsave.dll"))
			krkrsdl2_link_layerexsave_plugin();
		else
			krkrsdl2_link_layerexbtoa_plugin();
		ncbAutoRegister::LoadModule(short_name);
		if (TVPRegisteredPlugins.find(short_name) != TVPRegisteredPlugins.end())
		{
			if (ns_builtin_plugins.insert(short_name).second)
				TVPAddLog(ttstr(TJS_W("(info) loaded built-in plugin: ")) + short_name);
			return;
		}
	}
	// Kirikiroid2 tolerates requests for unsupported desktop modules, but
	// does not advertise them in getList(). Scripts retain their fallback.
	if (ns_unavailable_plugins.insert(short_name).second)
		TVPAddLog(ttstr(TJS_W("(warning) plugin unavailable on Switch: ")) + short_name);
	return;
#endif
#ifdef KRKRSDL2_ENABLE_PLUGINS
	// load plugin
	if(TVPPluginLoading)
		TVPThrowExceptionMessage(TVPCannnotLinkPluginWhilePluginLinking);
			// linking plugin while other plugin is linking, is prohibited
			// by data security reason.

	// check whether the same plugin was already loaded
	tTVPPluginVectorType::iterator i;
	for(i = TVPPluginVector.Vector.begin();
		i != TVPPluginVector.Vector.end(); i++)
	{
		if((*i)->Name == name) return;
	}

	tTVPPlugin * p;

	try
	{
		TVPPluginLoading = true;
		p = new tTVPPlugin(name, &TVPPluginVector.StorageProvider);
		TVPPluginLoading = false;
	}
	catch(...)
	{
		TVPPluginLoading = false;
		throw;
	}

	TVPPluginVector.Vector.push_back(p);
#endif
}
//---------------------------------------------------------------------------
#ifdef __SWITCH__
void TVPInitBuiltinLayerExtensions()
{
	// Kirikiroid2's Android bootstrap enables shrinkCopy as a default Layer
	// capability. Register it into each fresh engine after Layer is available;
	// the normal module registry keeps later explicit Plugins.link idempotent.
	TVPLoadPlugin(TJS_W("shrinkCopy.dll"));
}
#endif
//---------------------------------------------------------------------------
bool TVPUnloadPlugin(const ttstr & name)
{
	// unload plugin

#if defined(__SWITCH__)
	const ttstr short_name = TVPExtractStorageName(name).AsLowerCase();
	if (ns_builtin_plugins.find(short_name) != ns_builtin_plugins.end())
		return false; // Static classes/media stay alive for the script engine lifetime.
#endif
#ifdef KRKRSDL2_ENABLE_PLUGINS
	tTVPPluginVectorType::iterator i;
	for(i = TVPPluginVector.Vector.begin();
		i != TVPPluginVector.Vector.end(); i++)
	{
		if((*i)->Name == name)
		{
			if(!(*i)->Uninit()) return false;
			delete *i;
			TVPPluginVector.Vector.erase(i);
			return true;
		}
	}
	TVPThrowExceptionMessage(TVPNotLoadedPlugin, name);
	return false;
#else
	return true;
#endif
}
//---------------------------------------------------------------------------





#if 0
//---------------------------------------------------------------------------
// plug-in autoload support
//---------------------------------------------------------------------------
struct tTVPFoundPlugin
{
	tjs_string Path;
	tjs_string Name;
	bool operator < (const tTVPFoundPlugin &rhs) const { return Name < rhs.Name; }
};
static tjs_int TVPAutoLoadPluginCount = 0;
static void TVPSearchPluginsAt(std::vector<tTVPFoundPlugin> &list, tjs_string folder)
{
	WIN32_FIND_DATA ffd;
	HANDLE handle = ::FindFirstFile((folder + TJS_W("*.tpm")).c_str(), &ffd);
	if(handle != INVALID_HANDLE_VALUE)
	{
		BOOL cont;
		do
		{
			if(!(ffd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY))
			{
				tTVPFoundPlugin fp;
				fp.Path = folder;
				fp.Name = ffd.cFileName;
				list.push_back(fp);
			}
			cont = FindNextFile(handle, &ffd);
		} while(cont);
		FindClose(handle);
	}
}
#endif

void TVPLoadPluigins(void)
{
#if 0
	// This function searches plugins which have an extension of ".tpm"
	// in the default path:
	//    1. a folder which holds kirikiri executable
	//    2. "plugin" folder of it
	// Plugin load order is to be decided using its name;
	// aaa.tpm is to be loaded before aab.tpm (sorted by ASCII order)

	// search plugins from path: (exepath), (exepath)\system, (exepath)\plugin
	std::vector<tTVPFoundPlugin> list;

	tjs_string exepath = IncludeTrailingBackslash(ExtractFileDir(ExePath()));

	TVPSearchPluginsAt(list, exepath);
	TVPSearchPluginsAt(list, exepath + TJS_W("system\\"));
#ifdef TJS_64BIT_OS
	TVPSearchPluginsAt(list, exepath + TJS_W("plugin64\\"));
#else
	TVPSearchPluginsAt(list, exepath + TJS_W("plugin\\"));
#endif

	// sort by filename
	std::sort(list.begin(), list.end());

	// load each plugin
	TVPAutoLoadPluginCount = (tjs_int)list.size();
	for(std::vector<tTVPFoundPlugin>::iterator i = list.begin();
		i != list.end();
		i++)
	{
		TVPAddImportantLog(ttstr(TJS_W("(info) Loading ")) + ttstr(i->Name));
		TVPLoadPlugin(i->Path + i->Name);
	}
#endif
}
//---------------------------------------------------------------------------
#if 0
tjs_int TVPGetAutoLoadPluginCount() { return TVPAutoLoadPluginCount; }
#else
tjs_int TVPGetAutoLoadPluginCount() { return 0; }
#endif
//---------------------------------------------------------------------------




//---------------------------------------------------------------------------
// interface for built-in Wave decode plugins
//---------------------------------------------------------------------------
struct tTVPTSSModuleWrapper
{
	ITSSModule *TSSModule = nullptr;

	tTVPGetModuleInstanceProc GetModuleInstance = nullptr;

	std::vector<ttstr> SupportedExts;

	tTVPTSSModuleWrapper(tTVPGetModuleInstanceProc GetModuleInstanceProc, ITSSStorageProvider *storageprovider);
	~tTVPTSSModuleWrapper();
};
//---------------------------------------------------------------------------
tTVPTSSModuleWrapper::tTVPTSSModuleWrapper(tTVPGetModuleInstanceProc GetModuleInstanceProc, ITSSStorageProvider *storageprovider)
{
	GetModuleInstance = GetModuleInstanceProc;
	if(GetModuleInstance)
	{
		TSS_HWND mainwin = NULL;
#ifdef _WIN32
		mainwin = Application->GetHandle();
#endif
		HRESULT hr = GetModuleInstance(&TSSModule, storageprovider,
			 NULL, mainwin);
		if(FAILED(hr) || TSSModule == NULL)
			TVPThrowExceptionMessage(TJS_W("TSSModule retrieval failure"));

		// get supported extensions
		TSS_ULONG index = 0;
		while(true)
		{
			tjs_char mediashortname[33];
			tjs_char buf[256];
			HRESULT hr = TSSModule->GetSupportExts(index,
				mediashortname, buf, 255);
			if(hr == S_OK)
				SupportedExts.push_back(ttstr(buf).AsLowerCase());
			else
				break;
			index ++;
		}
	}
}
//---------------------------------------------------------------------------
tTVPTSSModuleWrapper::~tTVPTSSModuleWrapper()
{
	if(TSSModule) TSSModule->Release();
}
typedef std::vector<tTVPTSSModuleWrapper*> tTVPTSSModuleWrapperType;
struct tTVPTSSModuleWrapperVectorStruc
{
	tTVPTSSModuleWrapperType Vector;
} static TVPTSSModuleWrapperVector;

void TVPRegisterTSSWaveDecoder(tTVPGetModuleInstanceProc GetModuleInstance)
{
	tTVPTSSModuleWrapper * p;

	try
	{
		p = new tTVPTSSModuleWrapper(GetModuleInstance, &TVPPluginVector.StorageProvider);
	}
	catch(...)
	{
		throw;
	}

	TVPTSSModuleWrapperVector.Vector.push_back(p);
}
//---------------------------------------------------------------------------
// interface to Wave decode plugins
//---------------------------------------------------------------------------
ITSSWaveDecoder * TVPSearchAvailTSSWaveDecoder(const ttstr & storage, const ttstr & extension)
{
	{
		tTVPTSSModuleWrapperType::iterator i;
		for(i = TVPTSSModuleWrapperVector.Vector.begin();
			i != TVPTSSModuleWrapperVector.Vector.end(); i++)
		{
			if((*i)->TSSModule)
			{
				// check whether the plugin supports extension
				bool supported = false;
				std::vector<ttstr>::iterator ei;
				for(ei = (*i)->SupportedExts.begin(); ei != (*i)->SupportedExts.end(); ei++)
				{
					if(ei->GetLen() == 0) { supported = true; break; }
					if(extension == *ei) { supported = true; break; }
				}

				if(!supported) continue;

				// retrieve instance from (*i)->TSSModule
				IUnknown *intf = NULL;
				HRESULT hr = (*i)->TSSModule->GetMediaInstance(
					(tjs_char*)storage.c_str(), &intf);
				if(SUCCEEDED(hr))
				{
					try
					{
						// check  whether the instance has IID_ITSSWaveDecoder
						// interface.
						ITSSWaveDecoder * decoder;
						if(SUCCEEDED(intf->QueryInterface(IID_ITSSWaveDecoder,
							(void**) &decoder)))
						{
							intf->Release();
							return decoder; // OK
						}
					}
					catch(...)
					{
						intf->Release();
						throw;
					}
					intf->Release();
				}

			}
		}
	}
#ifdef KRKRSDL2_ENABLE_PLUGINS
	tTVPPluginVectorType::iterator i;
	for(i = TVPPluginVector.Vector.begin();
		i != TVPPluginVector.Vector.end(); i++)
	{
		if((*i)->TSSModule)
		{
			// check whether the plugin supports extension
			bool supported = false;
			std::vector<ttstr>::iterator ei;
			for(ei = (*i)->SupportedExts.begin(); ei != (*i)->SupportedExts.end(); ei++)
			{
				if(ei->GetLen() == 0) { supported = true; break; }
				if(extension == *ei) { supported = true; break; }
			}

			if(!supported) continue;

			// retrieve instance from (*i)->TSSModule
			IUnknown *intf = NULL;
			HRESULT hr = (*i)->TSSModule->GetMediaInstance(
				(tjs_char*)storage.c_str(), &intf);
			if(SUCCEEDED(hr))
			{
				try
				{
					// check  whether the instance has IID_ITSSWaveDecoder
					// interface.
					ITSSWaveDecoder * decoder;
					if(SUCCEEDED(intf->QueryInterface(IID_ITSSWaveDecoder,
						(void**) &decoder)))
					{
						intf->Release();
						return decoder; // OK
					}
				}
				catch(...)
				{
					intf->Release();
					throw;
				}
				intf->Release();
			}

		}
	}
#endif
	return NULL; // not found
}
//---------------------------------------------------------------------------
#if 0
//---------------------------------------------------------------------------
#ifdef TVP_SUPPORT_OLD_WAVEUNPACKER
IWaveUnpacker * TVPSearchAvailWaveUnpacker(const ttstr & storage, IStream **stream)
{
	tTVPPluginVectorType::iterator i;
	for(i = TVPPluginVector.Vector.begin();
		i != TVPPluginVector.Vector.end(); i++)
	{
		if((*i)->CreateWaveUnpacker) break;
	}
	if(i == TVPPluginVector.Vector.end()) return NULL; // KPI not found

	// retrieve IStream interface
	AnsiString ansiname = storage.AsAnsiString();

	tTJSBinaryStream *stream0 = NULL;
	long size;
	try
	{
		stream0 = TVPCreateStream(storage);
		size = (long)stream0->GetSize();
	}
	catch(...)
	{
		if(stream0) delete stream0;
		return NULL;
	}

	IStream *istream = new tTVPIStreamAdapter(stream0);

	try
	{

		for(i = TVPPluginVector.Vector.begin();
			i != TVPPluginVector.Vector.end(); i++)
		{
			if((*i)->CreateWaveUnpacker)
			{
				// call CreateWaveUnpacker to retrieve decoder instance
				IWaveUnpacker *out;
				HRESULT hr = (*i)->CreateWaveUnpacker(istream, size,
					ansiname.c_str(), &out);
				if(SUCCEEDED(hr))
				{
					*stream = istream;
					return out;
				}
			}
		}
	}
	catch(...)
	{
		istream->Release();
		return NULL;
	}
	istream->Release();
	return NULL; // not found
}
#endif
//---------------------------------------------------------------------------
//---------------------------------------------------------------------------
#ifdef TVP_SUPPORT_KPI
void * TVPSearchAvailKMPWaveDecoder(const ttstr & storage, KMPMODULE ** module,
	SOUNDINFO * info)
{
	tTVPPluginVectorType::iterator i;
	for(i = TVPPluginVector.Vector.begin();
		i != TVPPluginVector.Vector.end(); i++)
	{
		if((*i)->KMPModule) break;
	}
	if(i == TVPPluginVector.Vector.end()) return NULL; // KPI not found

	AnsiString localname;

	if(TJS_strchr(storage.c_str(), TVPArchiveDelimiter)) return NULL;
		// in-archive storage is not supported

	try
	{
		ttstr ln(TVPSearchPlacedPath(storage));
		TVPGetLocalName(ln);
		localname  = ln.AsAnsiString();
	}
	catch(...)
	{
		return NULL;
	}

	AnsiString ext = TVPExtractStorageExt(storage).AsAnsiString();

	for(i = TVPPluginVector.Vector.begin();
		i != TVPPluginVector.Vector.end(); i++)
	{
		if((*i)->KMPModule)
		{
			// search over available extensions
			const char **module_ext = (*i)->KMPModule->ppszSupportExts;
			while(*module_ext)
			{
				if(!strcmpi(ext.c_str(), *module_ext)) break;
				module_ext ++;
			}
			if(!*module_ext) continue; // not found in this plug-in

			*module = (*i)->KMPModule;
			HKMP hkmp = (*i)->KMPModule->Open(localname.c_str(), info);
			if(hkmp)
				(*i)->KMPModule->SetPosition(hkmp, 0);
					// rewind; some plug-ins crash when the initial rewind is
					// not processed...
			return hkmp;
		}
	}
	return NULL; // not found
}
#endif
//---------------------------------------------------------------------------
#endif





//---------------------------------------------------------------------------
// some service functions for plugin
//---------------------------------------------------------------------------
#include "zlib/zlib.h"
int ZLIB_uncompress(unsigned char *dest, unsigned long *destlen,
	const unsigned char *source, unsigned long sourcelen)
{
	return uncompress(dest, destlen, source, sourcelen);
}
//---------------------------------------------------------------------------
int ZLIB_compress(unsigned char *dest, unsigned long *destlen,
	const unsigned char *source, unsigned long sourcelen)
{
	return compress(dest, destlen, source, sourcelen);
}
//---------------------------------------------------------------------------
int ZLIB_compress2(unsigned char *dest, unsigned long *destlen,
	const unsigned char *source, unsigned long sourcelen, int level)
{
	return compress2(dest, destlen, source, sourcelen, level);
}
//---------------------------------------------------------------------------
#include "md5.h"
static char TVP_assert_md5_state_t_size[
	 (sizeof(TVP_md5_state_t) >= sizeof(md5_state_t))];
	// if this errors, sizeof(TVP_md5_state_t) is not equal to sizeof(md5_state_t).
	// sizeof(TVP_md5_state_t) must be equal to sizeof(md5_state_t).
//---------------------------------------------------------------------------
void TVP_md5_init(TVP_md5_state_t *pms)
{
	md5_init((md5_state_t*)pms);
}
//---------------------------------------------------------------------------
void TVP_md5_append(TVP_md5_state_t *pms, const tjs_uint8 *data, int nbytes)
{
	md5_append((md5_state_t*)pms, (const md5_byte_t*)data, nbytes);
}
//---------------------------------------------------------------------------
void TVP_md5_finish(TVP_md5_state_t *pms, tjs_uint8 *digest)
{
	md5_finish((md5_state_t*)pms, digest);
}
//---------------------------------------------------------------------------
#ifdef _WIN32
HWND TVPGetApplicationWindowHandle()
{
	return Application->GetHandle();
}
#endif
//---------------------------------------------------------------------------
void TVPProcessApplicationMessages()
{
#if 0
	Application->ProcessMessages();
#endif
}
//---------------------------------------------------------------------------
void TVPHandleApplicationMessage()
{
#if 0
	Application->HandleMessage();
#endif
}
//---------------------------------------------------------------------------
bool TVPRegisterGlobalObject(const tjs_char *name, iTJSDispatch2 * dsp)
{
	// register given object to global object
	tTJSVariant val(dsp);
	iTJSDispatch2 *global = TVPGetScriptDispatch();
	tjs_error er;
	try
	{
		er = global->PropSet(TJS_MEMBERENSURE, name, NULL, &val, global);
	}
	catch(...)
	{
		global->Release();
		return false;
	}
	global->Release();
	return TJS_SUCCEEDED(er);
}
//---------------------------------------------------------------------------
bool TVPRemoveGlobalObject(const tjs_char *name)
{
	// remove registration of global object
	iTJSDispatch2 *global = TVPGetScriptDispatch();
	if(!global) return false;
	tjs_error er;
	try
	{
		er = global->DeleteMember(0, name, NULL, global);
	}
	catch(...)
	{
		global->Release();
		return false;
	}
	global->Release();
	return TJS_SUCCEEDED(er);
}
//---------------------------------------------------------------------------
void TVPDoTryBlock(
	tTVPTryBlockFunction tryblock,
	tTVPCatchBlockFunction catchblock,
	tTVPFinallyBlockFunction finallyblock,
	void *data)
{
	try
	{
		tryblock(data);
	}
	catch(const eTJS & e)
	{
		if(finallyblock) finallyblock(data);
		tTVPExceptionDesc desc;
		desc.type = TJS_W("eTJS");
		desc.message = e.GetMessage();
		if(catchblock(data, desc)) throw;
		return;
	}
	catch(...)
	{
		if(finallyblock) finallyblock(data);
		tTVPExceptionDesc desc;
		desc.type = TJS_W("unknown");
		if(catchblock(data, desc)) throw;
		return;
	}
	if(finallyblock) finallyblock(data);
}
//---------------------------------------------------------------------------



//---------------------------------------------------------------------------
// TVPGetFileVersionOf
//---------------------------------------------------------------------------
#ifdef _WIN32
bool TVPGetFileVersionOf(const wchar_t* module_filename, tjs_int &major, tjs_int &minor, tjs_int &release, tjs_int &build)
{
	// retrieve file version
	major = minor = release = build = 0;

	VS_FIXEDFILEINFO *FixedFileInfo;
	BYTE *VersionInfo;
	bool got = false;

	UINT dum;
	DWORD dum2;

	tjs_char* filename = new tjs_char[TJS_strlen(module_filename) + 1];
	try
	{
		TJS_strcpy(filename, module_filename);

		DWORD size = ::GetFileVersionInfoSize (filename, &dum2);
		if(size)
		{
			VersionInfo = new BYTE[size + 2];
			try
			{
				if(::GetFileVersionInfo(filename, 0, size, (void*)VersionInfo))
				{
					if(::VerQueryValue((void*)VersionInfo, TJS_W("\\"), (void**)(&FixedFileInfo),
						&dum))
					{
						major   = FixedFileInfo->dwFileVersionMS >> 16;
						minor   = FixedFileInfo->dwFileVersionMS & 0xffff;
						release = FixedFileInfo->dwFileVersionLS >> 16;
						build   = FixedFileInfo->dwFileVersionLS & 0xffff;
						got = true;
					}
				}
			}
			catch(...)
			{
				delete [] VersionInfo;
				throw;
			}
			delete [] VersionInfo;
		}
	}
	catch(...)
	{
		delete [] filename;
		throw;
	}

	delete [] filename;

	return got;
}
//---------------------------------------------------------------------------
#endif



//---------------------------------------------------------------------------
// TVPCreateNativeClass_Plugins
//---------------------------------------------------------------------------
tTJSNativeClass * TVPCreateNativeClass_Plugins()
{
	tTJSNC_Plugins *cls = new tTJSNC_Plugins();


	// setup some platform-specific members
//---------------------------------------------------------------------------

//-- methods

//----------------------------------------------------------------------
TJS_BEGIN_NATIVE_METHOD_DECL(/*func. name*/link)
{
	if(numparams < 1) return TJS_E_BADPARAMCOUNT;

	ttstr name = *param[0];

	TVPLoadPlugin(name);

	return TJS_S_OK;
}
TJS_END_NATIVE_STATIC_METHOD_DECL_OUTER(/*object to register*/cls,
	/*func. name*/link)
//----------------------------------------------------------------------
TJS_BEGIN_NATIVE_METHOD_DECL(/*func. name*/unlink)
{
	if(numparams < 1) return TJS_E_BADPARAMCOUNT;

	ttstr name = *param[0];

	bool res = TVPUnloadPlugin(name);

	if(result) *result = (tjs_int)res;

	return TJS_S_OK;
}
TJS_END_NATIVE_STATIC_METHOD_DECL_OUTER(/*object to register*/cls,
	/*func. name*/unlink)
//----------------------------------------------------------------------
TJS_BEGIN_NATIVE_METHOD_DECL(getList)
{
	iTJSDispatch2 * array = TJSCreateArrayObject();
	try
	{
#ifdef KRKRSDL2_ENABLE_PLUGINS
		tTVPPluginVectorType::iterator i;
		tjs_int idx = 0;
		for(i = TVPPluginVector.Vector.begin(); i != TVPPluginVector.Vector.end(); i++)
		{
			tTJSVariant val = (*i)->Name.c_str();
			array->PropSetByNum(TJS_MEMBERENSURE, idx++, &val, array);
		}
#endif
#ifdef __SWITCH__
		tjs_int builtin_index = 0;
		for (const ttstr& name : ns_builtin_plugins)
		{
			tTJSVariant val(name.c_str());
			array->PropSetByNum(TJS_MEMBERENSURE, builtin_index++, &val, array);
		}
#endif

		if (result) *result = tTJSVariant(array, array);
	}
	catch(...)
	{
		array->Release();
		throw;
	}
	array->Release();
	return TJS_S_OK;
}
TJS_END_NATIVE_STATIC_METHOD_DECL_OUTER(cls, getList)
//---------------------------------------------------------------------------


//---------------------------------------------------------------------------
	return cls;
}
//---------------------------------------------------------------------------
