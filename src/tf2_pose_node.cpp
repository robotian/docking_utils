#include "docking_utils/tf2_pose_node.hpp"
#include <chrono>

#include "tf2/LinearMath/Transform.h"
#include "tf2_geometry_msgs/tf2_geometry_msgs.hpp"
#include "tf2_ros/qos.hpp"

using namespace std::chrono_literals;

namespace docking_utils
{
Tf2PoseNode::Tf2PoseNode(const rclcpp::NodeOptions & options)
: Node("tf2_pose_node", options)
{
  // Declare Parameters
  target_frame_ = this->declare_parameter<std::string>("target_frame", "base_link");
  output_frame_ = this->declare_parameter<std::string>("output_frame", "map");
  output_pose_topic_ = this->declare_parameter<std::string>("output_pose_topic", "output_pose");
  timeout_s_ = this->declare_parameter<double>("timeout", 0.1);
  frequency_hz_ = this->declare_parameter<double>("frequency", 10.0);
  // "tf": publish as each target_frame transform arrives on /tf, at its own stamp (default). "timer": every
  // 1/frequency s, the newest transform. The timer added ~25 ms of waiting on average and published half of a
  // 20 Hz tag detector's poses (j100_0921, 2026-12-02: tag TF 82 ms old at the lookup, 54 ms at detection).
  trigger_ = this->declare_parameter<std::string>("trigger", "tf");

  // Init TF2 (the listener spins its own thread, so a lookup with a timeout can wait in tf_callback)
  tf_buffer_ = std::make_unique<tf2_ros::Buffer>(this->get_clock());
  tf_listener_ = std::make_shared<tf2_ros::TransformListener>(*tf_buffer_, this);

  // Init Publisher
  pose_pub_ = this->create_publisher<geometry_msgs::msg::PoseStamped>(output_pose_topic_, 10);

  if (trigger_ == "timer") {
    auto interval = std::chrono::duration<double>(1.0 / frequency_hz_);
    timer_ = this->create_wall_timer(interval, std::bind(&Tf2PoseNode::timer_callback, this));
  } else {
    if (trigger_ != "tf") {
      RCLCPP_WARN(this->get_logger(), "Unknown trigger '%s': using 'tf'", trigger_.c_str());
      trigger_ = "tf";
    }
    tf_sub_ = this->create_subscription<tf2_msgs::msg::TFMessage>(
      "/tf", tf2_ros::DynamicListenerQoS(),
      std::bind(&Tf2PoseNode::tf_callback, this, std::placeholders::_1));
  }
  RCLCPP_INFO(this->get_logger(), "%s in %s -> %s (trigger %s, timeout %.2f s)", target_frame_.c_str(),
    output_frame_.c_str(), output_pose_topic_.c_str(), trigger_.c_str(), timeout_s_);
}

void Tf2PoseNode::publish(const geometry_msgs::msg::TransformStamped & transform)
{
  geometry_msgs::msg::PoseStamped pose_msg;
  pose_msg.header = transform.header;
  pose_msg.pose.position.x = transform.transform.translation.x;
  pose_msg.pose.position.y = transform.transform.translation.y;
  pose_msg.pose.position.z = transform.transform.translation.z;
  pose_msg.pose.orientation = transform.transform.rotation;
  pose_pub_->publish(pose_msg);
}

void Tf2PoseNode::tf_callback(const tf2_msgs::msg::TFMessage::ConstSharedPtr msg)
{
  for (const auto & t : msg->transforms) {
    if (t.child_frame_id != target_frame_) {
      continue;
    }
    rclcpp::Time stamp(t.header.stamp);
    if ((this->now() - stamp).seconds() > timeout_s_) {
      RCLCPP_DEBUG_THROTTLE(this->get_logger(), *this->get_clock(), 5000, "%s arrived stale: skipped",
        target_frame_.c_str());
      continue;
    }
    try {
      // output_frame -> the transform's parent at its stamp (the camera's chain), then the transform itself
      geometry_msgs::msg::TransformStamped out;
      if (t.header.frame_id == output_frame_) {
        out = t;
      } else {
        auto chain = tf_buffer_->lookupTransform(output_frame_, t.header.frame_id, stamp,
          rclcpp::Duration::from_seconds(0.05));
        tf2::Transform a, b;
        tf2::fromMsg(chain.transform, a);
        tf2::fromMsg(t.transform, b);
        out.transform = tf2::toMsg(a * b);
        out.header.frame_id = output_frame_;
        out.header.stamp = t.header.stamp;
        out.child_frame_id = target_frame_;
      }
      publish(out);
    } catch (const tf2::TransformException & ex) {
      RCLCPP_WARN_THROTTLE(this->get_logger(), *this->get_clock(), 5000, "TF Lookup Failed: %s", ex.what());
    }
  }
}

void Tf2PoseNode::timer_callback()
{
  try {
    // 1. Get the latest available transform
    auto transform = tf_buffer_->lookupTransform(
      output_frame_,
      target_frame_,
      tf2::TimePointZero);

    // 2. Check if the transform is stale (i.e. the TF publisher stopped)
    rclcpp::Time tf_time(transform.header.stamp);
    rclcpp::Duration age = this->now() - tf_time;

    if (age.seconds() > timeout_s_) {
      RCLCPP_DEBUG_THROTTLE(this->get_logger(), *this->get_clock(), 5000,
                           "TF is stale (age: %.2fs). Waiting for fresh data...", age.seconds());
      return; // Exit the callback without publishing
    }

    // 3. Build and publish the pose
    publish(transform);
  }
  catch (const tf2::TransformException & ex) {
    // Only print warnings if the node has been running for more than 3 seconds
    if (this->now().nanoseconds() > 3e9) {
      RCLCPP_WARN_THROTTLE(this->get_logger(), *this->get_clock(), 5000,
                           "TF Lookup Failed: %s", ex.what());
    }
  }
}

// void Tf2PoseNode::timer_callback()
// {
//   try {
//     // Note: Use lookupTransform (camelCase) in C++
//     // auto transform = tf_buffer_->lookupTransform(
//     //   output_frame_, 
//     //   target_frame_, 
//     //   tf2::TimePointZero, 
//     //   tf2::durationFromSec(timeout_s_)); // Note: durationFromSec (camelCase)
    
//     auto transform = tf_buffer_->lookupTransform(
//       output_frame_, 
//       target_frame_, 
//       tf2::TimePointZero);

//     geometry_msgs::msg::PoseStamped pose_msg;
//     pose_msg.header = transform.header;
//     pose_msg.pose.position.x = transform.transform.translation.x;
//     pose_msg.pose.position.y = transform.transform.translation.y;
//     pose_msg.pose.position.z = transform.transform.translation.z;
//     pose_msg.pose.orientation = transform.transform.rotation;

//     pose_pub_->publish(pose_msg);
//   }
//   catch (const tf2::TransformException & ex) {
//     RCLCPP_INFO_THROTTLE(this->get_logger(), *this->get_clock(), 5000, 
//                          "TF Lookup Failed: %s", ex.what());
//   }
// }
} // namespace docking_utils

#include "rclcpp_components/register_node_macro.hpp"
RCLCPP_COMPONENTS_REGISTER_NODE(docking_utils::Tf2PoseNode)