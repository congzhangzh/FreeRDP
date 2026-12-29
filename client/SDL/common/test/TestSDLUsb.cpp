/* The memory of the USB devices: what goes to the server, what the user is asked, and when */

#include <cstdio>

#include "../../SDL3/sdl_usb_model.hpp"

#define CHECK(what)                                                          \
	do                                                                       \
	{                                                                        \
		if (!(what))                                                         \
		{                                                                    \
			(void)fprintf(stderr, "%s:%d: %s\n", __func__, __LINE__, #what); \
			return -1;                                                       \
		}                                                                    \
	} while (0)

using sdl::usb::Command;
using sdl::usb::Found;
using sdl::usb::Model;
using sdl::usb::News;

static Found stick(const char* id = "001:004", bool shared = false)
{
	return { id, "0781:5567 42", "SanDisk Ultra", shared };
}

static Found scanner(const char* id = "001:005", bool shared = false)
{
	return { id, "04a9:1913 @1-3", "Canon LiDE", shared };
}

static bool is(const std::vector<Command>& list, const char* id, bool on)
{
	return (list.size() == 1) && (list.front().id == id) && (list.front().on == on) &&
	       !list.front().force;
}

static int checkChoose()
{
	Model model;
	/* there when the session starts: rows, no question, nothing goes */
	CHECK(model.rows().empty() && model.update({ stick(), scanner() }).empty());
	CHECK(!model.news() && (model.rows().size() == 2) && model.rows().at(0).here);
	CHECK(!model.rows().at(0).on);

	const auto on = model.press(0);
	CHECK(on && on->on && !on->force && (on->id == "001:004"));
	CHECK(model.rows().at(0).on && !model.press(0)); /* the first press is still on its way */
	CHECK(model.update({ stick("001:004", true), scanner() }).empty());
	model.switched("001:004", true, Model::End::Done);
	CHECK(model.rows().at(0).on && !model.rows().at(1).on && !model.news());

	const auto off = model.press(0);
	CHECK(off && !off->on && !model.rows().at(0).on);
	CHECK(model.update({ stick(), scanner() }).empty());
	model.switched("001:004", false, Model::End::Done);
	CHECK(!model.rows().at(0).on && !model.news() && !model.press(7));
	return 0;
}

static int checkPlugged()
{
	Model model;
	CHECK(model.update({ scanner() }).empty());
	/* udev gives it to the user a moment after it came: asked then, once */
	auto late = stick();
	late.allowed = false;
	CHECK(model.update({ scanner(), late }).empty() && !model.news());
	CHECK((model.closed() == 1) && !model.rows().at(1).here && !model.press(1));
	CHECK(model.update({ scanner(), stick() }).empty() && (model.closed() == 0));
	const auto news = model.news();
	CHECK(news && (news->kind == News::Kind::Fresh) && (news->place == 1));
	CHECK((news->name == "SanDisk Ultra") && !model.news());
	CHECK(model.update({ scanner(), stick() }).empty() && !model.news());

	/* pulled out before the question was read: none */
	auto other = stick("001:009");
	other.key = "0951:1666 7";
	CHECK(model.update({ scanner(), other }).empty() && model.update({ scanner() }).empty());
	CHECK(!model.news());

	/* a camera has its own switch: a row, no question here */
	Found camera{ "001:011", "046d:085e 1", "Webcam" };
	camera.media = true;
	CHECK(model.update({ scanner(), camera }).empty() && !model.news());
	CHECK(model.rows().back().here);
	return 0;
}

static int checkReturns()
{
	Model model;
	CHECK(model.update({ stick() }).empty() && model.press(0));
	CHECK(model.update({ stick("001:004", true) }).empty());
	model.switched("001:004", true, Model::End::Done);

	/* pulled out: gone without a word, and by itself again in another socket */
	CHECK(model.update({}).empty() && !model.news() && !model.rows().at(0).here);
	CHECK(is(model.update({ stick("001:021") }), "001:021", true) && !model.news());
	CHECK(model.update({ stick("001:021", true) }).empty());
	model.switched("001:021", true, Model::End::Done);

	/* a new connection has it again */
	model.lost();
	CHECK(!model.rows().at(0).here);
	CHECK(is(model.update({ stick("001:021"), scanner() }), "001:021", true) && !model.news());
	CHECK(model.update({ stick("001:021", true), scanner() }).empty());
	model.switched("001:021", true, Model::End::Done);

	/* switched off it stays off */
	CHECK(model.press(0) && model.update({ stick("001:021"), scanner() }).empty());
	model.switched("001:021", false, Model::End::Done);
	CHECK(model.update({ scanner() }).empty());
	CHECK(model.update({ scanner(), stick("001:022") }).empty() && !model.news());

	/* another device at the same address is another one */
	CHECK(model.press(0) && model.update({ scanner(), stick("001:022", true) }).empty());
	model.switched("001:022", true, Model::End::Done);
	CHECK(model.update({ scanner(), { "001:022", "1:2 3", "Something else" } }).empty());
	CHECK(!model.rows().at(0).here && model.news()->place == 2);
	return 0;
}

static int checkNamed()
{
	/* the command line's devices: the server has them in the first list */
	Model model;
	CHECK(model.update({ stick("001:004", true), scanner() }).empty() && !model.news());
	CHECK(model.rows().at(0).on && !model.rows().at(1).on);
	/* the channel takes such a one again by itself, before or after the list */
	CHECK(model.update({ scanner() }).empty());
	CHECK(model.update({ scanner(), stick("001:030", true) }).empty() && !model.news());
	CHECK(model.rows().at(0).on);
	return 0;
}

static int checkRefusals()
{
	Model model;
	CHECK(model.update({ stick() }).empty() && model.press(0));
	/* this computer can't open it */
	model.switched("001:004", true, Model::End::Failed);
	auto news = model.news();
	CHECK(news && (news->kind == News::Kind::Failed) && !model.rows().at(0).on);
	CHECK(model.update({ stick() }).empty()); /* and it is not tried again */

	/* the server gives it back, after the list or before it */
	CHECK(model.press(0) && model.update({ stick("001:004", true) }).empty());
	model.switched("001:004", true, Model::End::Done);
	CHECK(model.update({ stick() }).empty() && !model.news() && model.rows().at(0).on);
	CHECK(model.update({ stick() }).empty()); /* the next look says it too */
	news = model.news();
	CHECK(news && (news->kind == News::Kind::Refused) && !model.rows().at(0).on);
	CHECK(model.press(0) && model.update({ stick() }).empty());
	model.switched("001:004", true, Model::End::Done);
	CHECK(!model.news() && model.update({ stick() }).empty());
	news = model.news();
	CHECK(news && (news->kind == News::Kind::Refused) && !model.rows().at(0).on);
	CHECK(model.update({ stick() }).empty());

	/* gone while it is switched on: it does not come and go for ever */
	CHECK(model.press(0) && model.update({}).empty());
	CHECK(model.update({ stick("001:005") }).empty() && !model.rows().at(0).on);
	return 0;
}

/* at the end of a connection the devices' channels close first, and a list may still say so */
static int checkEnds()
{
	Model model;
	CHECK(model.update({ stick(), scanner() }).empty() && model.press(0));
	CHECK(model.update({ stick("001:004", true), scanner() }).empty());
	model.switched("001:004", true, Model::End::Done);
	CHECK(model.update({ stick(), scanner() }).empty());
	model.lost();
	CHECK(!model.news());
	CHECK(is(model.update({ stick(), scanner() }), "001:004", true) && !model.news());
	/* the same when it ends just as the device was switched on */
	CHECK(model.update({ stick(), scanner() }).empty());
	model.switched("001:004", true, Model::End::Done);
	model.lost();
	CHECK(is(model.update({ stick(), scanner() }), "001:004", true) && !model.news());
	model.switched("001:004", true, Model::End::Done);
	CHECK(model.update({ stick("001:004", true), scanner() }).empty());

	/* given for a moment and back again: nothing happened */
	CHECK(model.update({ stick(), scanner() }).empty());
	CHECK(model.update({ stick("001:004", true), scanner() }).empty() && !model.news());
	/* pressed while it is not clear: off, and it stays off */
	CHECK(model.update({ stick(), scanner() }).empty() && model.rows().at(0).on);
	CHECK(!model.press(0) && !model.rows().at(0).on);
	CHECK(model.update({ stick(), scanner() }).empty() && !model.news());
	return 0;
}

static int checkWriting()
{
	Model model;
	CHECK(model.update({ stick("001:004", true) }).empty());
	auto off = model.press(0);
	CHECK(off && !off->on);
	model.switched("001:004", false, Model::End::Busy);
	/* it stays with the server until the user says so */
	CHECK(model.rows().at(0).on);
	const auto news = model.news();
	CHECK(news && (news->kind == News::Kind::Busy) && (news->place == 0));
	CHECK(model.update({ stick("001:004", true) }).empty() && model.rows().at(0).on);
	off = model.press(0, true);
	CHECK(off && !off->on && off->force && model.update({ stick() }).empty());
	model.switched("001:004", false, Model::End::Done);
	CHECK(!model.rows().at(0).on && !model.news());
	return 0;
}

int TestSDLUsb(int argc, char* argv[])
{
	(void)argc;
	(void)argv;
	for (const auto check : { checkChoose, checkPlugged, checkReturns, checkNamed, checkRefusals,
	                          checkEnds, checkWriting })
	{
		if (const int rc = check())
			return rc;
	}
	return 0;
}
