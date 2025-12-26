#include <stdio.h>
#include <dirent.h>
#include <sys/types.h>
#include <sys/stat.h>
#include <unistd.h>
#include <string>
#include <map>
#ifdef EGL
#include <sstream>
#include <stdexcept>
#include <EGL/egl.h>
#include <GL/gl.h>
#endif
#include <TCFoundation/TCUserDefaults.h>
#include <TCFoundation/mystring.h>
#include <LDLib/LDSnapshotTaker.h>
#include <LDLib/LDrawModelViewer.h>
#include <LDLib/LDUserDefaultsKeys.h>
#include <LDLoader/LDLModel.h>
#include <TCFoundation/TCAutoreleasePool.h>
#include <TCFoundation/TCAlertManager.h>
#include <TCFoundation/TCProgressAlert.h>
#include <TCFoundation/TCLocalStrings.h>
#ifdef OSMESA
#include <GL/osmesa.h>
#endif
#include <TRE/TREMainModel.h>
#include "StudLogo.h"
#include "LDViewMessages.h"
#include <fstream>
#include <iostream>
#include <vector>
#include <json/json.hpp>

using json = nlohmann::json;

typedef std::map<std::string, std::string> StringMap;

#define DEPTH_BPP 24
// Note: buffer contains only color buffer, not depth and stencil.
#define BYTES_PER_PIXEL 4

class ProgressHandler: public TCObject
{
public:
	ProgressHandler(void)
	{
		TCAlertManager::registerHandler(TCProgressAlert::alertClass(), this,
			(TCAlertCallback)&ProgressHandler::alertCallback);
	}
protected:
	~ProgressHandler(void)
	{
	}
	void dealloc(void)
	{
		TCAlertManager::unregisterHandler(this);
		TCObject::dealloc();
	}
	void alertCallback(TCProgressAlert *progress)
	{
		if (progress->getMessage() && strlen(progress->getMessage()))
		{
			printf("%s: %f%%\n", progress->getMessage(),
				progress->getProgress() * 100.0f);
		}
	}
};

void setupDefaults(char *argv[])
{
	TCUserDefaults::setCommandLine(argv);
	// IniFile can be specified on the command line; if so, don't load a
	// different one.
	if (!TCUserDefaults::isIniFileSet())
	{
		char *homeDir = getenv("HOME");

		if (homeDir)
		{
			char *rcFilename = copyString(homeDir, 128);

			strcat(rcFilename, "/.ldviewrc");

			char *rcFilename2 = copyString(homeDir, 128);

			strcat(rcFilename2, "/.config/LDView/ldviewrc");
			if (!TCUserDefaults::setIniFile(rcFilename) &&
				!TCUserDefaults::setIniFile(rcFilename2))
			{
				printf("Error setting INI File to %s or %s\n", rcFilename,
				    rcFilename2);
			}
			delete rcFilename;
			delete rcFilename2;
		}
		else
		{
			printf("HOME environment variable not defined: cannot use "
				"~/.ldviewrc.\n");
		}
	}
	setDebugLevel(TCUserDefaults::longForKey("DebugLevel", 0, false));
}

#ifdef OSMESA
void *setupContext(OSMesaContext &ctx)
{
	void *buffer = NULL;
	int width = TCUserDefaults::longForKey("TileWidth", 1024, false);
	int height = TCUserDefaults::longForKey("TileHeight", 1024, false);
	int tileSize = TCUserDefaults::longForKey("TileSize", -1, false);

	if (tileSize > 0)
	{
		width = height = tileSize;
	}
	ctx = OSMesaCreateContextExt(OSMESA_RGBA, DEPTH_BPP, 8, 0, NULL);
	if (!ctx)
	{
		fprintf(stderr, "Error creating OSMesa context.\n");
		return NULL;
	}
	buffer = malloc(width * height * BYTES_PER_PIXEL * sizeof(GLubyte));
	if (OSMesaMakeCurrent(ctx, buffer, GL_UNSIGNED_BYTE, width, height))
	{
		// Explicitly set viewport - required for OSMesa to work correctly
		glViewport(0, 0, width, height);

		GLint viewport[4] = {0};
		glGetIntegerv(GL_VIEWPORT, viewport);
		if (viewport[2] != width || viewport[3] != height)
		{
			fprintf(stderr, "OSMesa initialization failed: viewport %d,%d,%d,%d\n",
				(int)viewport[0], (int)viewport[1], (int)viewport[2], (int)viewport[3]);
			free(buffer);
			buffer = NULL;
		}
	}
	else
	{
		printf("Error attaching buffer to context.\n");
		free(buffer);
		buffer = NULL;
	}
	return buffer;
}
#endif

bool dirExists(const std::string &path)
{
	struct stat buf;
	if (stat(path.c_str(), &buf) != 0)
	{
		return false;
	}
	return S_ISDIR(buf.st_mode);
}

bool fileOrDirExists(const std::string &path)
{
	struct stat buf;
	if (stat(path.c_str(), &buf) != 0)
	{
		return false;
	}
	return S_ISREG(buf.st_mode) || S_ISDIR(buf.st_mode);
}

bool findDirEntry(std::string &path)
{
	size_t lastSlash = path.rfind('/');
	if (lastSlash >= path.size())
	{
		return false;
	}
	std::string dirName = path.substr(0, lastSlash);
	std::string lowerFilename = lowerCaseString(path.substr(lastSlash + 1));
	DIR *dir = opendir(dirName.c_str());
	if (dir == NULL)
	{
		return false;
	}
	bool found = false;
	while (!found)
	{
		struct dirent *entry = readdir(dir);
		if (entry == NULL)
		{
			break;
		}
		std::string name = lowerCaseString(entry->d_name);
		if (name == lowerFilename)
		{
			path = dirName + '/' + entry->d_name;
			found = true;
		}
	}
	closedir(dir);
	return found;
}

bool fileCaseCallback(char *filename)
{
	StringMap s_pathMap;
	size_t count;
	char **components = componentsSeparatedByString(filename, "/", count);
	std::string lowerFilename = lowerCaseString(filename);

	StringMap::iterator it = s_pathMap.find(lowerFilename);
	if (it != s_pathMap.end())
	{
		strcpy(filename, it->second.c_str());
		return true;
	}
	if (count > 1)
	{
		bool ok = true;
		std::string builtPath = "/";
		for (size_t i = 1; i + 1 < count && ok; ++i)
		{
			builtPath += components[i];

			it = s_pathMap.find(builtPath);
			if (it != s_pathMap.end())
			{
				// Do nothing
			}
			else if (dirExists(builtPath))
			{
				s_pathMap[lowerCaseString(builtPath)] = builtPath;
			}
			else if (findDirEntry(builtPath))
			{
				s_pathMap[lowerCaseString(builtPath)] = builtPath;
				if (!dirExists(builtPath))
				{
					ok = false;
				}
			}
			else
			{
				ok = false;
			}
			if (ok)
			{
				builtPath += '/';
			}
		}
		if (ok)
		{
			builtPath += components[count - 1];
			if (findDirEntry(builtPath))
			{
				s_pathMap[lowerCaseString(builtPath)] = builtPath;
				ok = fileOrDirExists(builtPath);
			}
			else
			{
				ok = false;
			}
		}
		if (ok)
		{
			strcpy(filename, builtPath.c_str());
		}
		deleteStringArray(components, count);
		return ok;
	}
	return false;
}

// ============= BATCH MODE IMPLEMENTATION =============

// ============= BATCH MODE IMPLEMENTATION =============

bool doBatchMode(const std::string &batchFilePath, const std::string &outputDir)
{
	// Load batch JSON file
	std::ifstream batchFile(batchFilePath);
	if (!batchFile.is_open())
	{
		fprintf(stderr, "Error: Cannot open batch file: %s\n", batchFilePath.c_str());
		return false;
	}

	json batchData;
	try
	{
		batchFile >> batchData;
	}
	catch (const std::exception &e)
	{
		fprintf(stderr, "Error parsing batch JSON: %s\n", e.what());
		return false;
	}
	batchFile.close();

	// Get global settings
	json globalSettings = batchData.value("global", json::object());
	int width = globalSettings.value("width", 336);
	int height = globalSettings.value("height", 336);
	bool saveAlpha = globalSettings.value("save_alpha", true);
	std::string ldrawDir = globalSettings.value("ldraw_dir", "/usr/share/ldraw/ldraw");

	// Set LDraw directory
	TCUserDefaults::setStringForKey(ldrawDir.c_str(), "LDrawDir", false);

	// Process each render request
	json renders = batchData.value("renders", json::array());
	int totalRenders = renders.size();
	int completedRenders = 0;

	fprintf(stdout, "{\"status\": \"started\", \"total\": %d}\n", totalRenders);
	fflush(stdout);

	// Create shared model viewer and snapshot taker for GL context reuse
	// This is the KEY for batch optimization - one GL context for all renders
	LDrawModelViewer *viewer = new LDrawModelViewer(width, height);
	viewer->setNoUI(true);
	viewer->setViewMode(LDrawModelViewer::VMExamine);

	LDSnapshotTaker *taker = new LDSnapshotTaker(viewer);
	taker->setRenderSize(width, height);
	taker->setTrySaveAlpha(saveAlpha);

	// Track current loaded model for caching
	std::string currentModelFile = "";

	for (const auto &render : renders)
	{
		std::string id = render.value("id", "unknown");
		std::string modelFile = render.value("model_file", "");
		std::string outputFile = render.value("output_file", "");

		json camera = render.value("camera", json::object());
		float latitude = camera.value("latitude", 30.0f);
		float longitude = camera.value("longitude", 45.0f);

		if (modelFile.empty() || outputFile.empty())
		{
			fprintf(stderr, "Warning: Skipping render %s (missing model_file or output_file)\n", id.c_str());
			continue;
		}

		// Build full output path
		std::string fullOutputPath = outputDir + "/" + outputFile;

		try
		{
			// Set camera parameters
			TCUserDefaults::setLongForKey((long)latitude, "CameraLatitude", false);
			TCUserDefaults::setLongForKey((long)longitude, "CameraLongitude", false);

			// Only reload model if it's different from the current one
			// This is a HUGE optimization for rendering same part with multiple views
			if (modelFile != currentModelFile)
			{
				viewer->setFilename(modelFile.c_str());
				int loadResult = viewer->loadModel();

				if (loadResult < 0)
				{
					fprintf(stderr, "Warning: Failed to load model %s for render %s\n",
						modelFile.c_str(), id.c_str());
					continue;
				}
				currentModelFile = modelFile;
			}

			// Zoom to fit the model
			viewer->zoomToFit();

			// Render and save the snapshot
			// This uses the already-initialized GL context from the shared viewer
			bool success = taker->saveImage(fullOutputPath.c_str(), width, height, false);

			if (success)
			{
				completedRenders++;
				fprintf(stdout, "{\"status\": \"progress\", \"completed\": %d, \"current_id\": \"%s\", \"success\": true}\n",
					completedRenders, id.c_str());
			}
			else
			{
				fprintf(stderr, "Warning: Failed to save image for render %s to %s\n", id.c_str(), fullOutputPath.c_str());
				fprintf(stdout, "{\"status\": \"progress\", \"completed\": %d, \"current_id\": \"%s\", \"success\": false}\n",
					completedRenders, id.c_str());
			}
			fflush(stdout);
		}
		catch (const std::exception &e)
		{
			fprintf(stderr, "Error rendering %s: %s\n", id.c_str(), e.what());
			fprintf(stdout, "{\"status\": \"progress\", \"completed\": %d, \"current_id\": \"%s\", \"success\": false, \"error\": \"%s\"}\n",
				completedRenders, id.c_str(), e.what());
			fflush(stdout);
		}
	}

	// Clean up (snapshot taker will handle viewer cleanup)
	if (taker)
	{
		taker->release();
	}

	// Report completion
	fprintf(stdout, "{\"status\": \"completed\", \"total_completed\": %d, \"total_requested\": %d}\n",
		completedRenders, totalRenders);
	fflush(stdout);

	return completedRenders == totalRenders;
}

#ifdef EGL
void assertEGLError(const std::string& msg) {
	EGLint error = eglGetError();

	if (error != EGL_SUCCESS) {
		std::stringstream s;
		s << "EGL error 0x" << std::hex << error << " at " << msg;
		throw std::runtime_error(s.str());
	}
}

void assertOpenGLError(const std::string& msg) {
	GLenum error = glGetError();

	if (error != GL_NO_ERROR) {
		std::stringstream s;
		s << "OpenGL error 0x" << std::hex << error << " at " << msg;
		throw std::runtime_error(s.str());
	}
}

void setupEGL(EGLDisplay& display, EGLContext& context, EGLSurface& surface)
{
	EGLConfig config;
	EGLint configCount;
	EGLint attribs[] = {
		EGL_SURFACE_TYPE, EGL_PBUFFER_BIT,
		EGL_RENDERABLE_TYPE, EGL_OPENGL_BIT,
		EGL_COLOR_BUFFER_TYPE, EGL_RGB_BUFFER,
		EGL_RED_SIZE, 8,
		EGL_GREEN_SIZE, 8,
		EGL_BLUE_SIZE, 8,
		EGL_ALPHA_SIZE, 8,
		EGL_DEPTH_SIZE, 24,
		EGL_STENCIL_SIZE, 8,
		EGL_BUFFER_SIZE, 24,
		EGL_NONE,
	};
	EGLint pbufferAttribs[] = {
		EGL_WIDTH, 1024,
		EGL_HEIGHT, 1024,
		EGL_NONE,
	};

	eglBindAPI(EGL_OPENGL_API);
	assertEGLError("eglBindAPI");

	display = eglGetDisplay(EGL_DEFAULT_DISPLAY);
	assertEGLError("eglGetDisplay");

	eglInitialize(display, NULL, NULL);
	assertEGLError("eglInitialize");

	eglChooseConfig(display, attribs, &config, 1, &configCount);
	assertEGLError("eglChooseConfig");

	printf("EGL configCount: %d\n", configCount);

	surface = eglCreatePbufferSurface(display, config, pbufferAttribs);
	assertEGLError("eglCreatePbufferSurface");

	context = eglCreateContext(display, config, EGL_NO_CONTEXT, NULL);
	assertEGLError("eglCreateContext");

	if (!eglMakeCurrent(display, surface, surface, context))
	{
		throw std::runtime_error("Error making current.");
	}
	glViewport(0, 0, 1024, 1024);
	assertOpenGLError("glViewport");
	GLint viewport[4] = {0};
	glGetIntegerv(GL_VIEWPORT, viewport);
	assertOpenGLError("glGetIntegerv");
	if (viewport[2] == 0 || viewport[3] == 0 || glGetString(GL_VENDOR) == NULL)
	{
		throw std::runtime_error("EGL initialization failed.");
	}
}
#endif

int main(int argc, char *argv[])
{
#ifdef OSMESA
	void *buffer = NULL;
	OSMesaContext ctx;
#endif
	int stringTableSize = sizeof(LDViewMessages_bytes);
	char *stringTable = new char[sizeof(LDViewMessages_bytes) + 1];
	bool useEGL = false;
#ifdef EGL
	EGLDisplay display = NULL;
	EGLContext context = NULL;
	EGLSurface surface = NULL;
#endif
	memcpy(stringTable, LDViewMessages_bytes, stringTableSize);
	stringTable[stringTableSize] = 0;
	TCLocalStrings::setStringTable(stringTable);
	setupDefaults(argv);
#ifdef EGL
	bool ignoreEGL = TCUserDefaults::boolForKey(IGNORE_EGL_KEY, false, false);
	try
	{
		if (!ignoreEGL)
		{
			setupEGL(display, context, surface);
			useEGL = true;
		}
	}
	catch (std::runtime_error e)
	{
		// Do nothing.
	}
	catch (...)
	{
	}
#endif
	// Check for batch mode
	bool isBatchMode = false;
	std::string batchFilePath;
	std::string outputDir = ".";

	// Parse command line for batch mode flags
	// Syntax: ldview --batch <json_file> <output_dir>
	for (int i = 1; i < argc; ++i)
	{
		std::string arg = argv[i];
		if (arg == "--batch" && i + 2 < argc)
		{
			isBatchMode = true;
			batchFilePath = argv[++i];
			outputDir = argv[++i];
			break;
		}
	}

	if (useEGL
#ifdef OSMESA
		|| (buffer = setupContext(ctx)) != NULL
#endif
	   )
	{
		//ProgressHandler *progressHandler = new ProgressHandler;

		TREMainModel::setStudTextureData(StudLogo_bytes,
			sizeof(StudLogo_bytes));
		LDLModel::setFileCaseCallback(fileCaseCallback);

		// Route to batch mode or normal mode
		if (isBatchMode && !batchFilePath.empty())
		{
			doBatchMode(batchFilePath, outputDir);
		}
		else
		{
			LDSnapshotTaker::doCommandLine();
		}

#ifdef EGL
		if (display != NULL)
		{
			eglDestroyContext(display, context);
			eglDestroySurface(display, surface);
			eglTerminate(display);
		}
#endif
		if (!useEGL)
		{
#ifdef OSMESA
			OSMesaDestroyContext(ctx);
			free(buffer);
#endif
		}
		//TCObject::release(progressHandler);
	}
	TCAutoreleasePool::processReleases();
	return 0;
}
