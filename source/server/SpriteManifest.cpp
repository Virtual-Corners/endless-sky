/* SpriteManifest.cpp
Copyright (c) 2027 by Virtual Corners

Endless Sky is free software: you can redistribute it and/or modify it under the
terms of the GNU General Public License as published by the Free Software
Foundation, either version 3 of the License, or (at your option) any later version.

Endless Sky is distributed in the hope that it will be useful, but WITHOUT ANY
WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A
PARTICULAR PURPOSE. See the GNU General Public License for more details.

You should have received a copy of the GNU General Public License along with
this program. If not, see <https://www.gnu.org/licenses/>.
*/

#include "SpriteManifest.h"

#include "../Angle.h"
#include "../Files.h"
#include "../GameData.h"
#include "../image/ImageBuffer.h"
#include "../image/ImageFileData.h"
#include "../image/ImageSet.h"
#include "../image/Mask.h"
#include "../image/MaskManager.h"
#include "../Point.h"
#include "ServerBuildId.h"
#include "../image/Sprite.h"
#include "../image/SpriteLoadManager.h"
#include "../image/SpriteSet.h"
#include "../TaskQueue.h"

#include <atomic>
#include <charconv>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <locale>
#include <map>
#include <memory>
#include <set>
#include <sstream>
#include <thread>
#include <vector>

using namespace std;

namespace {
	const string HEADER = "endless-sky-sprite-manifest";
	const int FORMAT = 1;

	using Outline = vector<Point>;
	using FrameMask = vector<Outline>;


	struct Entry {
		float width = 0.f;
		float height = 0.f;
		int frames = 0;
		double area = 0.;
		// One entry per frame for masked sprites; empty otherwise.
		vector<FrameMask> masks;
	};


	struct Manifest {
		string build;
		// The data sources the sprites came from: "resources", then plugin folders.
		vector<string> sources;
		map<string, Entry> sprites;
		// Image files that failed to decode.
		vector<string> errors;
	};


	// Limits a manifest must respect; anything outside them is corrupt.
	const float MAX_SIZE = 16384.f;
	const int MAX_FRAMES = 4096;
	const int64_t MAX_PIXELS = 1LL << 30;


	// Name the loaded data sources the same way on every machine: the resource
	// folder's location differs between the build and the server image.
	vector<string> SourceNames()
	{
		vector<string> names;
		for(const filesystem::path &source : GameData::Sources())
		{
			if(names.empty())
				names.push_back("resources");
			else
			{
				const filesystem::path folder = source.has_filename() ? source : source.parent_path();
				names.push_back(folder.filename().string());
			}
		}
		return names;
	}


	// Collision masks exist only for these image folders (see ImageSet).
	bool IsMasked(const string &name)
	{
		return name.starts_with("ship/") || name.starts_with("asteroid/");
	}


	// Round-trip exact number formatting.
	string Number(double value)
	{
		char buffer[32];
		snprintf(buffer, sizeof(buffer), "%.17g", value);
		return buffer;
	}


	// The 1x frames of one sprite, in order, as ImageSet would use them.
	using FramePaths = vector<ImageFileData>;


	map<string, FramePaths> FindFrames()
	{
		map<string, map<size_t, ImageFileData>> found;
		for(const filesystem::path &source : GameData::Sources())
		{
			const filesystem::path directory = source / "images";
			for(const filesystem::path &path : Files::RecursiveList(directory))
				if(ImageSet::IsImage(path))
				{
					ImageFileData data(path, directory);
					auto &frames = found[data.name];
					// Only 1x color frames decide a sprite's size, frames, area, and masks.
					// A later source (a plugin) replaces the same frame.
					if(!data.is2x && !data.isSwizzleMask)
						frames.insert_or_assign(data.frameNumber, std::move(data));
				}
		}
		map<string, FramePaths> result;
		for(auto &[name, frames] : found)
		{
			FramePaths &paths = result[name];
			// Frames must run from 0 with no gaps; ImageSet drops anything after a gap.
			for(size_t i = 0; frames.contains(i); ++i)
				paths.push_back(std::move(frames.at(i)));
		}
		return result;
	}


	// Read one sprite's data from its image files, using the same decoding and
	// mask tracing as the game. Masks are kept too, if asked for.
	Entry ReadSprite(const string &name, const FramePaths &paths, vector<Mask> *traced, vector<string> &errors)
	{
		Entry entry;
		if(paths.empty())
			return entry;
		const bool masked = IsMasked(name);
		auto buffer = make_unique<ImageBuffer>(static_cast<int>(paths.size()));
		int loaded = buffer->Read(paths[0], 0, !masked);
		if(loaded > 1)
		{
			// An image sequence: one file holds every frame.
			buffer = make_unique<ImageBuffer>(loaded);
			loaded = buffer->Read(paths[0], 0, !masked);
		}
		else if(loaded && masked)
			for(size_t i = 1; i < paths.size(); ++i)
				if(!buffer->Read(paths[i], static_cast<int>(i)))
				{
					// The game would skip this frame's mask; a manifest must not
					// trace uninitialized pixels, so refuse the sprite outright.
					errors.push_back(paths[i].path.string());
					return Entry();
				}
		if(!loaded)
		{
			errors.push_back(paths[0].path.string());
			return entry;
		}

		entry.width = buffer->Width();
		entry.height = buffer->Height();
		entry.frames = buffer->Frames();
		if(masked)
		{
			entry.area = buffer->CalculateArea();
			vector<Mask> masks(entry.frames);
			for(int i = 0; i < entry.frames; ++i)
			{
				masks[i].Create(*buffer, i, name);
				entry.masks.push_back(masks[i].Outlines());
			}
			if(traced)
				*traced = std::move(masks);
		}
		return entry;
	}


	// Read every sprite from the image files, spread across threads.
	Manifest FromImages(map<string, vector<Mask>> *traced = nullptr)
	{
		const map<string, FramePaths> frames = FindFrames();
		vector<const pair<const string, FramePaths> *> work;
		for(const auto &item : frames)
			work.push_back(&item);

		Manifest manifest;
		manifest.build = ServerBuildId();
		manifest.sources = SourceNames();
		vector<Entry> entries(work.size());
		vector<vector<Mask>> masks(work.size());
		vector<vector<string>> errors(work.size());
		atomic<size_t> next = 0;
		auto worker = [&]() {
			for(size_t i = next++; i < work.size(); i = next++)
			{
				// An exception escaping a thread would end the process; record it.
				try {
					entries[i] = ReadSprite(work[i]->first, work[i]->second, traced ? &masks[i] : nullptr, errors[i]);
				}
				catch(const exception &e)
				{
					errors[i].push_back(work[i]->first + ": " + e.what());
				}
			}
		};
		vector<thread> threads;
		for(unsigned i = 0; i < max(1u, thread::hardware_concurrency()); ++i)
			threads.emplace_back(worker);
		for(thread &thread : threads)
			thread.join();

		for(size_t i = 0; i < work.size(); ++i)
		{
			manifest.sprites[work[i]->first] = std::move(entries[i]);
			manifest.errors.insert(manifest.errors.end(), errors[i].begin(), errors[i].end());
			if(traced && !masks[i].empty())
				(*traced)[work[i]->first] = std::move(masks[i]);
		}
		return manifest;
	}


	// Parse a number the way it was written, independent of the C locale.
	// Floating-point from_chars isn't in Apple's libc++ or in GCC 10 (the Steam
	// runtime), so floats go through a classic-locale stream, one token at a time.
	template<class T>
	bool ParseNumber(const char *&cursor, const char *end, T &value)
	{
		while(cursor < end && *cursor == ' ')
			++cursor;
		if constexpr(is_floating_point_v<T>)
		{
			const char *tokenEnd = cursor;
			while(tokenEnd < end && *tokenEnd != ' ')
				++tokenEnd;
			if(tokenEnd == cursor)
				return false;
			istringstream in(string(cursor, tokenEnd));
			in.imbue(locale::classic());
			in >> value;
			if(in.fail() || in.peek() != char_traits<char>::eof() || !isfinite(value))
				return false;
			cursor = tokenEnd;
			return true;
		}
		else
		{
			const auto result = from_chars(cursor, end, value);
			if(result.ec != errc() || result.ptr == cursor)
				return false;
			cursor = result.ptr;
			return true;
		}
	}


	bool Read(const filesystem::path &path, Manifest &manifest, string &error)
	{
		ifstream in(path);
		if(!in)
		{
			error = "can't open " + path.string();
			return false;
		}
		string line;
		int lineNumber = 0;
		Entry *entry = nullptr;
		FrameMask *mask = nullptr;
		bool ended = false;
		// Check that a finished sprite has one mask per frame, or none.
		string entryName;
		auto checkEntry = [&]() {
			if(!entry)
				return true;
			// Ship and asteroid sprites always carry one mask per frame.
			if(IsMasked(entryName) && entry->frames > 0)
				return static_cast<int>(entry->masks.size()) == entry->frames;
			return entry->masks.empty() || static_cast<int>(entry->masks.size()) == entry->frames;
		};
		auto fail = [&](const string &why) {
			error = path.string() + " line " + to_string(lineNumber) + ": " + why;
			return false;
		};
		while(getline(in, line))
		{
			++lineNumber;
			if(line.empty() && lineNumber > 1)
				continue;
			const size_t tab = line.find('\t');
			const string kind = line.substr(0, tab);
			const string rest = tab == string::npos ? string() : line.substr(tab + 1);
			if(ended)
				return fail("text after the end line");
			if(lineNumber == 1)
			{
				if(kind != HEADER || rest != to_string(FORMAT))
					return fail("not a sprite manifest in format " + to_string(FORMAT));
			}
			else if(kind == "build")
				manifest.build = rest;
			else if(kind == "source")
				manifest.sources.push_back(rest);
			else if(kind == "sprite")
			{
				if(!checkEntry())
					return fail("the previous sprite's masks don't match its frames");
				// The name may contain spaces but never tabs.
				const size_t nameEnd = rest.find('\t');
				if(nameEnd == string::npos || !nameEnd)
					return fail("malformed sprite line");
				const string name = rest.substr(0, nameEnd);
				if(manifest.sprites.contains(name))
					return fail("sprite listed twice: " + name);
				entry = &manifest.sprites[name];
				entryName = name;
				mask = nullptr;
				const char *cursor = rest.c_str() + nameEnd + 1;
				const char *end = rest.c_str() + rest.size();
				if(!ParseNumber(cursor, end, entry->width) || !ParseNumber(cursor, end, entry->height)
						|| !ParseNumber(cursor, end, entry->frames) || !ParseNumber(cursor, end, entry->area)
						|| cursor != end)
					return fail("malformed sprite line");
				// Sizes are whole pixels, and the buffer Load() sizes from them must
				// fit in an int.
				const int64_t pixels = static_cast<int64_t>(entry->width) * static_cast<int64_t>(entry->height)
					* max(entry->frames, 1);
				if(entry->width < 0.f || entry->width > MAX_SIZE || entry->height < 0.f || entry->height > MAX_SIZE
						|| entry->width != floor(entry->width) || entry->height != floor(entry->height)
						|| entry->frames < 0 || entry->frames > MAX_FRAMES || entry->area < 0. || pixels > MAX_PIXELS)
					return fail("sprite values out of range: " + name);
			}
			else if(kind == "mask")
			{
				if(!entry)
					return fail("mask before any sprite");
				entry->masks.emplace_back();
				mask = &entry->masks.back();
			}
			else if(kind == "outline")
			{
				if(!mask)
					return fail("outline before any mask");
				Outline outline;
				const char *cursor = rest.c_str();
				const char *end = rest.c_str() + rest.size();
				while(cursor < end)
				{
					double x = 0.;
					double y = 0.;
					if(!ParseNumber(cursor, end, x) || !ParseNumber(cursor, end, y))
						return fail("malformed outline");
					outline.emplace_back(x, y);
				}
				if(outline.empty())
					return fail("empty outline");
				mask->push_back(std::move(outline));
			}
			else if(kind == "end")
			{
				// The last line counts the sprites, so a cut-off file is refused.
				size_t count = 0;
				const char *cursor = rest.c_str();
				const char *end = rest.c_str() + rest.size();
				if(!ParseNumber(cursor, end, count) || cursor != end || count != manifest.sprites.size())
					return fail("the sprite count doesn't match");
				if(!checkEntry())
					return fail("the last sprite's masks don't match its frames");
				ended = true;
			}
			else
				return fail("unknown line \"" + kind + "\"");
		}
		if(lineNumber == 0)
			return fail("the file is empty");
		if(!ended)
			return fail("the file is incomplete (no end line)");
		if(manifest.sprites.empty())
			return fail("the manifest lists no sprites");
		return true;
	}
}



bool SpriteManifest::Write(const filesystem::path &path, string &error)
{
	if(!strcmp(ServerBuildId(), "unknown"))
	{
		error = "this build has no build ID (no git checkout and no ES_SERVER_BUILD_ID)";
		return false;
	}
	const Manifest manifest = FromImages();
	if(!manifest.errors.empty())
	{
		error = to_string(manifest.errors.size()) + " image(s) failed to decode, the first: " + manifest.errors.front();
		return false;
	}
	ofstream out(path);
	if(!out)
	{
		error = "can't write " + path.string();
		return false;
	}
	out << HEADER << '\t' << FORMAT << '\n';
	out << "build\t" << manifest.build << '\n';
	for(const string &source : manifest.sources)
		out << "source\t" << source << '\n';
	for(const auto &[name, entry] : manifest.sprites)
	{
		out << "sprite\t" << name << '\t' << Number(entry.width) << ' ' << Number(entry.height) << ' '
			<< entry.frames << ' ' << Number(entry.area) << '\n';
		for(const FrameMask &mask : entry.masks)
		{
			out << "mask\n";
			for(const Outline &outline : mask)
			{
				out << "outline\t";
				for(size_t i = 0; i < outline.size(); ++i)
					out << (i ? " " : "") << Number(outline[i].X()) << ' ' << Number(outline[i].Y());
				out << '\n';
			}
		}
	}
	out << "end\t" << manifest.sprites.size() << '\n';
	out.close();
	if(!out)
	{
		error = "failed while writing " + path.string();
		return false;
	}
	return true;
}



bool SpriteManifest::Load(const filesystem::path &path, string &error)
{
	Manifest manifest;
	if(!Read(path, manifest, error))
		return false;
	if(!strcmp(ServerBuildId(), "unknown") || manifest.build != ServerBuildId())
	{
		error = "sprite manifest doesn't match this build (manifest build \"" + manifest.build
			+ "\", server build \"" + ServerBuildId() + "\")";
		return false;
	}
	if(manifest.sources != SourceNames())
	{
		auto join = [](const vector<string> &names) {
			string result;
			for(const string &name : names)
				result += (result.empty() ? "" : ", ") + name;
			return result;
		};
		error = "sprite manifest was written for other data sources (manifest: " + join(manifest.sources)
			+ "; loaded: " + join(SourceNames()) + ")";
		return false;
	}

	for(auto &[name, entry] : manifest.sprites)
	{
		Sprite *sprite = SpriteSet::Modify(name);
		if(entry.frames > 0 && entry.width > 0.f && entry.height > 0.f)
		{
			// Sprite only takes dimensions from a buffer. The pixels are never
			// written or read, so the operating system never commits them.
			ImageBuffer dimensions(entry.frames);
			dimensions.Allocate(static_cast<int>(entry.width), static_cast<int>(entry.height));
			sprite->LoadDimensions(dimensions);
		}
		if(entry.area)
			sprite->SetArea(entry.area);
		if(!entry.masks.empty())
		{
			vector<Mask> masks(entry.masks.size());
			for(size_t i = 0; i < masks.size(); ++i)
				masks[i].SetOutlines(std::move(entry.masks[i]));
			GameData::GetMaskManager().SetMasks(sprite, std::move(masks));
		}
	}
	return true;
}



bool SpriteManifest::Compare(const filesystem::path &path, string &report)
{
	Manifest stored;
	if(!Read(path, stored, report))
		return false;
	map<string, vector<Mask>> tracedMasks;
	const Manifest live = FromImages(&tracedMasks);

	ostringstream out;
	int differences = 0;
	auto note = [&](const string &what) {
		if(++differences <= 50)
			out << what << '\n';
	};
	if(stored.build != live.build)
		note("build: manifest \"" + stored.build + "\", this build \"" + live.build + "\"");
	if(stored.sources != live.sources)
		note("the data sources differ");
	for(const string &failed : live.errors)
		note("image failed to decode: " + failed);
	for(const auto &[name, entry] : live.sprites)
	{
		auto it = stored.sprites.find(name);
		if(it == stored.sprites.end())
		{
			note("missing from the manifest: " + name);
			continue;
		}
		const Entry &other = it->second;
		if(entry.width != other.width || entry.height != other.height || entry.frames != other.frames)
			note("size or frames differ: " + name);
		if(entry.area != other.area)
			note("area differs: " + name);
		if(entry.masks.size() != other.masks.size())
			note("mask frame count differs: " + name);
		else
			for(size_t i = 0; i < entry.masks.size(); ++i)
				if(entry.masks[i].size() != other.masks[i].size())
					note("mask outline count differs: " + name + " frame " + to_string(i));
				else
					for(size_t j = 0; j < entry.masks[i].size(); ++j)
						if(entry.masks[i][j] != other.masks[i][j])
							note("mask outline differs: " + name + " frame " + to_string(i));
	}
	for(const auto &[name, entry] : stored.sprites)
		if(!live.sprites.contains(name))
			note("in the manifest but not in the images: " + name);

	// Collision parity: every mask rebuilt from the manifest must collide exactly
	// like the one traced from the image. Probe each with rays through its center
	// and around its edge.
	int probedMasks = 0;
	int animatedFrames = 0;
	for(const auto &[name, entry] : stored.sprites)
	{
		if(entry.masks.empty() || !tracedMasks.contains(name))
			continue;
		const vector<Mask> &traced = tracedMasks[name];
		if(traced.size() != entry.masks.size())
			continue;
		for(size_t i = 0; i < traced.size(); ++i)
		{
			Mask rebuilt;
			rebuilt.SetOutlines(entry.masks[i]);
			++probedMasks;
			if(entry.frames > 1)
				++animatedFrames;
			if(rebuilt.Radius() != traced[i].Radius())
			{
				note("mask radius differs: " + name + " frame " + to_string(i));
				continue;
			}
			const double reach = 2. * traced[i].Radius() + 1.;
			for(int step = 0; step < 16; ++step)
			{
				const Angle direction(step * 22.5);
				const Point offset = direction.Rotate(Point(reach * .1 * (step % 4), 0.));
				const Point start = offset - direction.Unit() * reach;
				const Point move = direction.Unit() * (2. * reach);
				const Angle facing(step * 7.);
				if(rebuilt.Collide(start, move, facing) != traced[i].Collide(start, move, facing))
				{
					note("mask collision differs: " + name + " frame " + to_string(i));
					break;
				}
			}
		}
	}
	// Single-player parity: the game's own image pipeline (ImageSet, with its
	// deferred loading forced) must produce the same sizes and masks. Area is
	// left out: upstream counts it from unread pixels (see docs/server-mode.md).
	int gameMasks = 0;
	for(const auto &[name, entry] : stored.sprites)
		if(IsMasked(name))
			SpriteLoadManager::LoadDeferred(SpriteLoadManager::LoadingQueue(), SpriteSet::Get(name));
	SpriteLoadManager::LoadingQueue().FinishAllTasks();
	for(const auto &[name, entry] : stored.sprites)
	{
		const Sprite *sprite = SpriteSet::Get(name);
		if(sprite->Width() != entry.width || sprite->Height() != entry.height)
			note("size differs from the game's image load: " + name);
		// A fully loaded sprite's frame count is reset when uploads are prevented,
		// so masked sprites prove their frames through one mask per frame below.
		if(!IsMasked(name) && sprite->Frames() != entry.frames)
			note("frame count differs from the game's image load: " + name + " (game "
				+ to_string(sprite->Frames()) + ", manifest " + to_string(entry.frames) + ")");
		if(!IsMasked(name) || !sprite->HasDimensions())
			continue;
		const vector<Mask> &game = GameData::GetMaskManager().GetMasks(sprite, Point(1., 1.));
		if(game.size() != entry.masks.size())
		{
			note("mask frame count differs from the game's image load: " + name);
			continue;
		}
		for(size_t i = 0; i < game.size(); ++i, ++gameMasks)
			if(game[i].Outlines() != entry.masks[i])
				note("mask differs from the game's image load: " + name + " frame " + to_string(i));
	}
	out << "Matched " << gameMasks << " mask frames against the game's own image load.\n";

	out << "Probed collisions on " << probedMasks << " mask frames (" << animatedFrames
		<< " from animated sprites).\n";

	if(differences > 50)
		out << "... and " << differences - 50 << " more\n";
	out << differences << " difference(s) across " << live.sprites.size() << " sprites.";
	report = out.str();
	return !differences;
}
