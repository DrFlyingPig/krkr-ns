//---------------------------------------------------------------------------
/*
	TJS2 Script Engine
	Copyright (C) 2000 W.Dee <dee@kikyou.info> and contributors

	See details of license at "license.txt"
*/
//---------------------------------------------------------------------------
// Script block caching
//---------------------------------------------------------------------------

#include "tjsCommHead.h"

#include "tjs.h"
#include "tjsScriptCache.h"
#include "tjsScriptBlock.h"
#include "tjsByteCodeLoader.h"
#ifdef __SWITCH__
#include "UtilStreams.h"
#endif

#define TJS_SCRIPT_CACHE_MAX 64


// currently this object holds only anonymous, single-context expression.

namespace TJS
{
//---------------------------------------------------------------------------
// tTJSScriptCache - a class to cache script blocks
//---------------------------------------------------------------------------
tTJSScriptCache::tTJSScriptCache(tTJS *owner)
	: Cache(TJS_SCRIPT_CACHE_MAX)
{
	Owner = owner;
}
//---------------------------------------------------------------------------
tTJSScriptCache::~tTJSScriptCache()
{
}
#ifdef __SWITCH__
bool tTJSScriptCache::EvalFontProperty(const ttstr &source, iTJSDispatch2 *context)
{
	// PreRenderFontEx generates these declarations for every UI layer. Keep
	// the compiled bytes and let the VM create a new property for each font.
	if (!context || source.GetLen() < 100 || source.c_str()[0] != TJS_W('p')) return false;
#define FONT_PROPERTY(name) TJS_W("property " #name " { getter { return __propertyHook._" #name "; } " \
	"setter(v) { with (__propertyHook) { ." #name " =  .__" #name "('" #name "', ._" #name " = v); } } }")
	constexpr const tjs_char *properties[] = {
		FONT_PROPERTY(face), FONT_PROPERTY(height), FONT_PROPERTY(angle),
		FONT_PROPERTY(bold), FONT_PROPERTY(italic),
	};
#undef FONT_PROPERTY
	static_assert(std::size(properties) == std::tuple_size<decltype(FontPropertyByteCode)>::value);
	for (size_t index = 0; index < std::size(properties); ++index)
	{
		if (TJS_strcmp(source.c_str(), properties[index]) != 0) continue;
		auto &bytes = FontPropertyByteCode[index];
		if (bytes.empty())
		{
			tTVPMemoryStream stream;
			Owner->CompileScript(source.c_str(), &stream, false, false, true);
			const auto *begin = static_cast<const tjs_uint8 *>(stream.GetInternalBuffer());
			bytes.assign(begin, begin + stream.GetSize());
		}
		LoadByteCode(bytes.data(), bytes.size(), nullptr, context, nullptr);
		return true;
	}
	return false;
}
#endif
//---------------------------------------------------------------------------
void tTJSScriptCache::ExecScript(const tjs_char *script, tTJSVariant *result,
		iTJSDispatch2 * context,
		const tjs_char *name, tjs_int lineofs)
{
	// currently this does nothing with normal script blocks.
	tTJSScriptBlock *blk = new tTJSScriptBlock(Owner);

	try
	{
		if(name) blk->SetName(name, lineofs);
		blk->SetText(result, script, context, false);
	}
	catch(...)
	{
		blk->Release();
		throw;
	}

	blk->Release();

}
//---------------------------------------------------------------------------
void tTJSScriptCache::ExecScript(const ttstr &script, tTJSVariant *result,
		iTJSDispatch2 * context,
		const ttstr *name, tjs_int lineofs)
{
	tTJSScriptBlock *blk = new tTJSScriptBlock(Owner);

	try
	{
		if(name) blk->SetName(name->c_str(), lineofs);
		blk->SetText(result, script.c_str(), context, false);
	}
	catch(...)
	{
		blk->Release();
		throw;
	}

	blk->Release();
}
//---------------------------------------------------------------------------
void tTJSScriptCache::EvalExpression(const tjs_char *expression,
	tTJSVariant *result, iTJSDispatch2 * context,
	const tjs_char *name, tjs_int lineofs)
{
	// currently this works only with anonymous script blocks.
	if(name)
	{
		tTJSScriptBlock *blk = new tTJSScriptBlock(Owner);

		try
		{
			blk->SetName(name, lineofs);
			blk->SetText(result, expression, context, true);
		}
		catch(...)
		{
			blk->Release();
			throw;
		}

		blk->Release();
		return;
	}

	// search through script block cache
	tScriptCacheData data;
	data.Script = expression;
	data.ExpressionMode = true;
	data.MustReturnResult = result != NULL;

	tjs_uint32 hash = tScriptCacheHashFunc::Make(data);

	tScriptBlockHolder *holder = Cache.FindAndTouchWithHash(data, hash);

	if(holder)
	{
		// found in cache

		// A nested eval can evict this entry while the block is executing.
		tScriptBlockHolder executing(*holder);
		executing.GetObjectNoAddRef()->ExecuteTopLevelScript(result, context);
		return;
	}

	// not found in cache
	tTJSScriptBlock *blk = new tTJSScriptBlock(Owner);

	try
	{
		blk->SetText(result, expression, context, true);
	}
	catch(...)
	{
		blk->Release();
		throw;
	}

	// add to cache
	if(blk->IsReusable())
	{
		// currently only single-context script block is cached
		tScriptBlockHolder newholder(blk);
		Cache.AddWithHash(data, hash, newholder);
	}

	blk->Release();
	return;
}
//---------------------------------------------------------------------------
void tTJSScriptCache::EvalExpression(const ttstr &expression, tTJSVariant *result,
		iTJSDispatch2 * context,
		const ttstr *name, tjs_int lineofs)
{
	// currently this works only with anonymous script blocks.

	// note that this function is basically the same as function above.

	if(name && !name->IsEmpty())
	{
		tTJSScriptBlock *blk = new tTJSScriptBlock(Owner);

		try
		{
			blk->SetName(name->c_str(), lineofs);
			blk->SetText(result, expression.c_str(), context, true);
		}
		catch(...)
		{
			blk->Release();
			throw;
		}

		blk->Release();
		return;
	}

#ifdef __SWITCH__
	if (!result && EvalFontProperty(expression, context)) return;
#endif
	// search through script block cache
	tScriptCacheData data;
	data.Script = expression;
	data.ExpressionMode = true;
	data.MustReturnResult = result != NULL;

	tjs_uint32 hash = tScriptCacheHashFunc::Make(data);

	tScriptBlockHolder *holder = Cache.FindAndTouchWithHash(data, hash);

	if(holder)
	{
		// found in cache

		tScriptBlockHolder executing(*holder);
		executing.GetObjectNoAddRef()->ExecuteTopLevelScript(result, context);
		return;
	}

	// not found in cache
	tTJSScriptBlock *blk = new tTJSScriptBlock(Owner);

	try
	{
		blk->SetText(result, expression.c_str(), context, true);
	}
	catch(...)
	{
		blk->Release();
		throw;
	}

	// add to cache
	if(blk->IsReusable())
	{
		// currently only single-context script block is cached
		tScriptBlockHolder newholder(blk);
		Cache.AddWithHash(data, hash, newholder);
	}

	blk->Release();
	return;
}
//---------------------------------------------------------------------------
// for Bytecode
void tTJSScriptCache::LoadByteCode( const tjs_uint8* buff, size_t len, tTJSVariant *result,
		iTJSDispatch2 *context, const tjs_char *name )
{
	tTJSByteCodeLoader* loader = new tTJSByteCodeLoader();
	tTJSScriptBlock* blk = NULL;
	try {
		blk = loader->ReadByteCode( Owner, name, buff, len );
		if( blk != NULL ) {
			// blk->Dump();
			blk->ExecuteTopLevel( result, context );
		} else {
			TJS_eTJSScriptError( TJSByteCodeBroken, blk, 0 );
		}
	} catch(...) {
		if( blk ) blk->Release();
		delete loader;
		throw;
	}
	if( blk ) blk->Release();
	delete loader;
}
//---------------------------------------------------------------------------
} // namespace TJS
