#ifndef SPINE_PRIVATEMEMBER_H_
#define SPINE_PRIVATEMEMBER_H_

/// Gets pointers to private members of spine-cpp. The names of private members are allowed in an explicit instantiation of a template, this is standard C++.
/// If spine-cpp changes the name or the type of a member, it does not compile, so nothing goes wrong silently.
///
/// A template can only be instantiated in its own namespace. So every .cpp writes SPINE_DEFINE_EXPOSE once in its unnamed namespace and then declares the members it needs:
///
/// namespace {
/// SPINE_DEFINE_EXPOSE;
/// SPINE_EXPOSE(BoneRotation, Bone, _rotation, float);
/// }
/// bone.*get(BoneRotation()) = 30;
#define SPINE_DEFINE_EXPOSE                                      \
	template<class Member, typename Member::Type Pointer>        \
	struct Expose {                                              \
		friend typename Member::Type get(Member) { return Pointer; } \
	}

#define SPINE_EXPOSE(Name, Class, Member, ...) \
	struct Name {                              \
		typedef __VA_ARGS__ Class::*Type;      \
		friend Type get(Name);                 \
	};                                         \
	template struct Expose<Name, &Class::Member>

#endif
